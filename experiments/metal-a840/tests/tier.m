// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "candidate.h"
#include <stdint.h>
#include <math.h>

typedef struct {
    MTLResourceID textures[4];
    MTLResourceID samplers[2];
    uint64_t values;
} Table;

int main(int argc, char **argv) {
    @autoreleasepool {
        id<MTLDevice> dev = candidate();
        if (!dev || argc != 2 || (strcmp(argv[1],"encoded") && strcmp(argv[1],"raw") && strcmp(argv[1],"gpu"))) return 1;
        if (dev.argumentBuffersSupport != MTLArgumentBuffersTier2) {
            fprintf(stderr, "Tier 2 unavailable\n");
            return 2;
        }
        NSLog(@"tier=%lu samplers=%lu bary=%d", dev.argumentBuffersSupport, dev.maxArgumentBufferSamplerCount, dev.supportsShaderBarycentricCoordinates);
        NSError *error = nil;
        NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
          "struct Table {array<texture2d<float>,4> t [[id(0)]]; array<sampler,2> s [[id(4)]]; constant uint *v [[id(6)]]; };\n"
          "kernel void sampleTable(constant Table &tab [[buffer(0)]], device float *out [[buffer(1)]], uint i [[thread_position_in_grid]]) {"
          "float u = (i & 4) ? 1.5 : 0.5;"
          "out[i] = tab.t[i%4].sample(tab.s[(i/8)%2],float2(u,0.5),level(0)).x + float(tab.v[i]); }\n"
          "kernel void copyTable(device const uint *in [[buffer(0)]], device uint *out [[buffer(1)]], uint i [[thread_position_in_grid]]) { out[i]=in[i]; }";
        id<MTLLibrary> lib = [dev newLibraryWithSource:src options:nil error:&error];
        if (!lib) { NSLog(@"library %@", error); return 2; }
        id<MTLFunction> fn = [lib newFunctionWithName:@"sampleTable"];
        id<MTLComputePipelineState> pipeline = [dev newComputePipelineStateWithFunction:fn error:&error];
        if (!pipeline) { NSLog(@"pipeline %@",error); return 3; }
        id<MTLArgumentEncoder> arg = [fn newArgumentEncoderWithBufferIndex:0];
        printf("encoderLength=%lu table=%zu mode=%s\n",arg.encodedLength,sizeof(Table),argv[1]);
        BOOL encoded = strcmp(argv[1],"encoded")==0;
        BOOL gpuCopy = strcmp(argv[1],"gpu")==0;
        if (encoded && !arg) return 4;
        NSUInteger length = MAX(sizeof(Table),arg.encodedLength);
        id<MTLBuffer> buf = [dev newBufferWithLength:length options:0];
        id<MTLBuffer> values = [dev newBufferWithLength:64*sizeof(uint32_t) options:0];
        id<MTLBuffer> result = [dev newBufferWithLength:64*sizeof(float) options:0];
        if (!buf.contents || !values.contents || !result.contents) return 5;
        memset(buf.contents,0,length);
        memset(result.contents,0xff,result.length);
        Table *tab = buf.contents;
        if (encoded) [arg setArgumentBuffer:buf offset:0];
        __attribute__((objc_precise_lifetime)) NSMutableArray *textures = [NSMutableArray array];
        __attribute__((objc_precise_lifetime)) NSMutableArray *samplers = [NSMutableArray array];
        for (unsigned i = 0; i < 4; i++) {
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatR32Float width:2 height:2 mipmapped:NO];
            td.storageMode = MTLStorageModeShared;
            td.usage = MTLTextureUsageShaderRead;
            id<MTLTexture> t = [dev newTextureWithDescriptor:td];
            if (!t) return 6;
            float color[4] = {i+1,i+1,i+1,i+1};
            [t replaceRegion:MTLRegionMake2D(0,0,2,2) mipmapLevel:0 withBytes:color bytesPerRow:8];
            [textures addObject:t];
            if (encoded) [arg setTexture:t atIndex:i];
            else tab->textures[i] = t.gpuResourceID;
        }
        for (unsigned i = 0; i < 2; i++) {
            MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
            sd.supportArgumentBuffers = YES;
            sd.sAddressMode = i ? MTLSamplerAddressModeClampToZero : MTLSamplerAddressModeClampToEdge;
            id<MTLSamplerState> s = [dev newSamplerStateWithDescriptor:sd];
            if (!s) return 7;
            [samplers addObject:s];
            if (encoded) [arg setSamplerState:s atIndex:4+i];
            else tab->samplers[i] = s.gpuResourceID;
        }
        for (NSUInteger i=0; i<64; ++i) ((uint32_t *)values.contents)[i] = i+11;
        if (encoded) [arg setBuffer:values offset:0 atIndex:6];
        else tab->values = values.gpuAddress;
        if (!encoded && tab->values != values.gpuAddress) return 8;
        id<MTLCommandQueue> queue = [dev newCommandQueue];
        if (gpuCopy) {
            id<MTLBuffer> dst = [dev newBufferWithLength:length options:0];
            id<MTLComputePipelineState> cp = [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"copyTable"] error:&error];
            if (!cp || !dst) return 9;
            id<MTLCommandBuffer> cb=[queue commandBuffer];
            id<MTLComputeCommandEncoder> ce=[cb computeCommandEncoder];
            [ce setComputePipelineState:cp];
            [ce setBuffer:buf offset:0 atIndex:0];
            [ce setBuffer:dst offset:0 atIndex:1];
            [ce dispatchThreadgroups:MTLSizeMake(sizeof(Table)/4,1,1) threadsPerThreadgroup:MTLSizeMake(1,1,1)];
            [ce endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            if (cb.status!=MTLCommandBufferStatusCompleted || memcmp(dst.contents,buf.contents,sizeof(Table))) return 10;
            buf=dst;
            queue=[dev newCommandQueue];
        }
        id<MTLCommandBuffer> cb=[queue commandBuffer];
        id<MTLComputeCommandEncoder> ce=[cb computeCommandEncoder];
        [ce setComputePipelineState:pipeline];
        [ce setBuffer:buf offset:0 atIndex:0];
        [ce setBuffer:result offset:0 atIndex:1];
        for(id<MTLTexture> t in textures) [ce useResource:t usage:MTLResourceUsageRead];
        [ce useResource:values usage:MTLResourceUsageRead];
        [ce dispatchThreadgroups:MTLSizeMake(2,1,1) threadsPerThreadgroup:MTLSizeMake(32,1,1)];
        [ce endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        NSLog(@"status=%lu error=%@ samplers=%lu", cb.status, cb.error,samplers.count);
        if(cb.status!=MTLCommandBufferStatusCompleted) return 11;
        unsigned bad = 0;
        for (unsigned i=0; i<64; ++i) {
            float expected = i+11+((i&12)==12 ? 0 : i%4+1);
            float got = ((float *)result.contents)[i];
            if (got!=expected && ++bad<=8) printf("index=%u got=%g expected=%g\n",i,got,expected);
        }
        printf("checked=64 mismatches=%u\n",bad);
        return bad ? 12 : 0;
    }
}
