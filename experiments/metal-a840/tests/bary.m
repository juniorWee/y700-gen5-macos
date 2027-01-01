// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "candidate.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <simd/simd.h>
#include <math.h>

typedef struct { double x, y; } ScreenPoint;
static const NSUInteger side = 64;

static NSString * const shader =
    @"#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "vertex float4 vert(uint i [[vertex_id]], constant float4 *p [[buffer(0)]]) { return p[i]; }\n"
    "fragment float4 perspective(float3 b [[barycentric_coord]]) { return float4(b, 1); }\n"
    "fragment float4 linear(float3 b [[barycentric_coord, center_no_perspective]]) { return float4(b, 1); }\n";

static double edge(ScreenPoint a, ScreenPoint b, ScreenPoint p) {
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc > 2 || (argc == 2 && strcmp(argv[1], "indexed"))) return 1;
        BOOL indexed = argc > 1 && strcmp(argv[1], "indexed") == 0;
        printf("indexed=%d\n", indexed);
        id<MTLDevice> device = candidate();
        if (!device || !device.supportsShaderBarycentricCoordinates) return 1;
        printf("device=%s barycentric=%d\n", device.name.UTF8String, device.supportsShaderBarycentricCoordinates);

        NSError *error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:shader options:nil error:&error];
        if (!library) {
            fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
            return 1;
        }
        MTLTextureDescriptor *textureDesc = [MTLTextureDescriptor
            texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float width:side height:side mipmapped:NO];
        textureDesc.usage = MTLTextureUsageRenderTarget;
        textureDesc.storageMode = MTLStorageModeShared;
        id<MTLTexture> texture = [device newTextureWithDescriptor:textureDesc];
        id<MTLCommandQueue> queue = [device newCommandQueue];
        if (!texture || !queue) return 1;

        const ScreenPoint triangle[3] = {{7, 9}, {56, 14}, {19, 55}};
        const float varyingW[3] = {0.5f, 2.0f, 3.0f};
        unsigned checked = 0;
        unsigned cases = 0;
        double maxError = 0;
        double minPerspectiveThird = INFINITY, maxPerspectiveThird = -INFINITY;
        for (NSString *mode in @[@"perspective", @"linear"]) {
            const BOOL perspective = [mode isEqualToString:@"perspective"];
            MTLRenderPipelineDescriptor *pipeDesc = [MTLRenderPipelineDescriptor new];
            pipeDesc.vertexFunction = [library newFunctionWithName:@"vert"];
            pipeDesc.fragmentFunction = [library newFunctionWithName:mode];
            pipeDesc.colorAttachments[0].pixelFormat = texture.pixelFormat;
            id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:pipeDesc error:&error];
            if (!pipeline) {
                fprintf(stderr, "%s\n", error.localizedDescription.UTF8String);
                return 1;
            }

            for (unsigned reverse = 0; reverse < 2; ++reverse) {
                for (unsigned rotation = 0; rotation < 3; ++rotation) {
                    for (unsigned nonuniform = 0; nonuniform < 2; ++nonuniform) {
                        ScreenPoint vertices[3];
                        double clipW[3];
                        simd_float4 clip[3];
                        for (unsigned v = 0; v < 3; ++v) {
                            unsigned index = (rotation + (reverse ? 3 - v : v)) % 3;
                            vertices[v] = triangle[index];
                            clipW[v] = nonuniform ? varyingW[index] : 1.0;
                            const double x = 2 * vertices[v].x / side - 1;
                            const double y = 1 - 2 * vertices[v].y / side;
                            clip[v] = (simd_float4){x * clipW[v], y * clipW[v], 0, clipW[v]};
                        }
                        MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                        pass.colorAttachments[0].texture = texture;
                        pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                        pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                        pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 0);
                        id<MTLCommandBuffer> command = [queue commandBuffer];
                        id<MTLRenderCommandEncoder> encoder = [command renderCommandEncoderWithDescriptor:pass];
                        if (!encoder) return 1;
                        [encoder setCullMode:MTLCullModeNone];
                        [encoder setRenderPipelineState:pipeline];
                        if (indexed) {
                            simd_float4 buffer[6] = {0};
                            uint16_t indices[] = {5, 1, 3};
                            for (NSUInteger i=0; i<3; ++i) buffer[indices[i]] = clip[i];
                            id<MTLBuffer> index = [device newBufferWithBytes:indices length:sizeof(indices) options:0];
                            [encoder setVertexBytes:buffer length:sizeof(buffer) atIndex:0];
                            [encoder drawIndexedPrimitives:MTLPrimitiveTypeTriangle indexCount:3
                                indexType:MTLIndexTypeUInt16 indexBuffer:index indexBufferOffset:0];
                        } else {
                            [encoder setVertexBytes:clip length:sizeof(clip) atIndex:0];
                            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                        }
                        [encoder endEncoding];
                        [command commit];
                        [command waitUntilCompleted];
                        if (command.status != MTLCommandBufferStatusCompleted) {
                            fprintf(stderr, "%s\n", command.error.localizedDescription.UTF8String);
                            return 1;
                        }

                        float pixels[64][64][4];
                        [texture getBytes:pixels bytesPerRow:sizeof(pixels[0])
                               fromRegion:MTLRegionMake2D(0, 0, side, side) mipmapLevel:0];
                        const double area = edge(vertices[0], vertices[1], vertices[2]);
                        unsigned casePixels = 0;
                        for (unsigned y = 0; y < side; ++y) {
                            for (unsigned x = 0; x < side; ++x) {
                                ScreenPoint sample = {x + 0.5, y + 0.5};
                                double b[3] = {
                                    edge(vertices[1], vertices[2], sample) / area,
                                    edge(vertices[2], vertices[0], sample) / area,
                                    edge(vertices[0], vertices[1], sample) / area
                                };
                                if (b[0] <= 0.02 || b[1] <= 0.02 || b[2] <= 0.02) continue;
                                if (perspective) {
                                    // Apple M4 reports the first two terms scaled by reciprocal clip W.
                                    // The last term is their complement in this shader.
                                    b[0] /= clipW[0];
                                    b[1] /= clipW[1];
                                    b[2] = 1.0 - b[0] - b[1];
                                }
                                const float *pixel = pixels[y][x];
                                const double sum = pixel[0] + pixel[1] + pixel[2];
                                if (!(fabs(sum - 1) < 0.002)) {
                                    fprintf(stderr, "%s invalid weight sum %g at %u,%u\n", mode.UTF8String, sum, x, y);
                                    return 1;
                                }
                                if (perspective && nonuniform) {
                                    minPerspectiveThird = fmin(minPerspectiveThird, pixel[2]);
                                    maxPerspectiveThird = fmax(maxPerspectiveThird, pixel[2]);
                                }
                                if (x == 8 && y == 10 && nonuniform && !rotation && !reverse) {
                                    printf("%s sample pixel=%u,%u raw=[%.9g,%.9g,%.9g] expected=[%.9g,%.9g,%.9g]\n",
                                           mode.UTF8String, x, y, pixel[0], pixel[1], pixel[2], b[0], b[1], b[2]);
                                }
                                for (unsigned v = 0; v < 3; ++v) {
                                    const double observed = pixel[v];
                                    const double delta = fabs(observed - b[v]);
                                    if (pixels[y][x][3] != 1 || !(delta < 0.002)) {
                                        fprintf(stderr, "%s reverse=%u rotation=%u nonuniform_w=%u pixel=%u,%u channel=%u got=%g expected=%g\n",
                                                mode.UTF8String, reverse, rotation, nonuniform, x, y, v, pixels[y][x][v], b[v]);
                                        return 1;
                                    }
                                    maxError = fmax(maxError, delta);
                                }
                                ++casePixels;
                            }
                        }
                        if (!casePixels) return 1;
                        ++cases;
                        checked += casePixels;
                        printf("PASS %s reverse=%u rotation=%u nonuniform_w=%u pixels=%u\n",
                               mode.UTF8String, reverse, rotation, nonuniform, casePixels);
                    }
                }
            }
        }
        printf("PASS cases=%u interior_pixel_checks=%u max_abs_error=%.9g\n", cases, checked, maxError);
        printf("raw_perspective_third_nonuniform_w=[%.9g, %.9g]\n", minPerspectiveThird, maxPerspectiveThird);
    }
}
