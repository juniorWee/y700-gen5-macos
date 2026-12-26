// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tests that work on one large picture: a chain of Core Image filters, MPS convolutions, and Vision's face detection.
#import "Work.h"
#import <CoreGraphics/CoreGraphics.h>
#import <CoreImage/CoreImage.h>
#import <CoreML/CoreML.h>
#import <MetalPerformanceShaders/MetalPerformanceShaders.h>
#import <Vision/Vision.h>

static void rows(size_t count, void (^work)(size_t row))
{
    dispatch_apply(count, DISPATCH_APPLY_AUTO, work);
}

// ---- Core Image ---------------------------------------------------------------------------------------------------------------------------

// Slow slopes, fine grain, hard edges and small bright points: something for every filter to do. BGRA, the same on every machine.
static NSData *scene(size_t width, size_t height)
{
    NSMutableData *data = [NSMutableData dataWithLength:width * height * 4];
    uint8_t *to = data.mutableBytes;
    if (!to) return nil;
    rows(height, ^(size_t y) {
        uint32_t grain = work_start((uint32_t)y, 5);
        for (size_t x = 0; x < width; ++x) {
            grain ^= grain << 13, grain ^= grain >> 17, grain ^= grain << 5;
            const int noise = (int)(grain & 15) - 8, square = ((x / 97 + y / 61) & 7) == 0 ? 60 : 0;
            const int point = x % 211 < 3 && y % 173 < 3 ? 200 : 0;
            const int b = (int)(x * 200 / width) + noise + point, g = (int)(y * 180 / height) + square + noise + point;
            const int r = (int)((x + y) * 210 / (width + height)) + square / 2 + noise + point;
            uint8_t *p = to + (y * width + x) * 4;
            p[0] = (uint8_t)MAX(0, MIN(255, b)), p[1] = (uint8_t)MAX(0, MIN(255, g)), p[2] = (uint8_t)MAX(0, MIN(255, r)), p[3] = 255;
        }
    });
    return data;
}

static CIFilter *filter(NSString *name, CIImage *image, NSDictionary *values)
{
    CIFilter *f = [CIFilter filterWithName:name];
    [f setDefaults];
    if (image) [f setValue:image forKey:kCIInputImageKey];
    for (NSString *key in values) [f setValue:values[key] forKey:key];
    return f;
}

// Eight filters in the order somebody would use them on a photograph: exposure, noise, colours, sharpness twice, a colour table, and a blur that grows
// towards the bottom. Only such whose arithmetic is known, because the processors' picture is calculated below in C: Core Image's own "software renderer"
// is no second opinion, macOS 27 gives a context on the same GPU for it.
enum { kCube = 32, kSharp = 7 };
static const float kExposure = 0.35f, kUnsharpRadius = 5, kUnsharp = 0.5f, kSoft = 24, kSoftFrom = 0.2f, kSoftTo = 0.6f;
static const float kMatrix[3][4] = {{1.10f, -0.06f, -0.04f, 0.004f}, {-0.05f, 1.08f, -0.03f, 0.002f}, {-0.02f, -0.10f, 1.12f, 0}};

static void sharpWeights(float *k)           // 7 x 7 without any symmetry, sum 1
{
    float sum = 0;
    for (int i = 0; i < kSharp * kSharp; ++i) sum += k[i] = -0.004f * (float)(work_start((uint32_t)i, 7) >> 30);
    k[kSharp * kSharp / 2] += 1 - sum;
}

static NSData *cubeTable(void)               // a little warmer, darker shadows
{
    NSMutableData *cube = [NSMutableData dataWithLength:kCube * kCube * kCube * 16];
    float *at = cube.mutableBytes;
    for (int b = 0; b < kCube; ++b)
        for (int g = 0; g < kCube; ++g)
            for (int r = 0; r < kCube; ++r, at += 4) {
                const float x = r / (kCube - 1.f), y = g / (kCube - 1.f), z = b / (kCube - 1.f);
                at[0] = MIN(1.f, x * (.9f + .15f * x)), at[1] = y * (.92f + .08f * y), at[2] = z * (.85f + .1f * z), at[3] = 1;
            }
    return cube;
}

static CIImage *worked(CIImage *image, CGRect whole)
{
    CIImage *(^edges)(CIImage *) = ^(CIImage *i) { return [i imageByCroppingToRect:whole].imageByClampingToExtent; };      // the edge's pixels go on outside
    float k[kSharp * kSharp];
    CGFloat weights[kSharp * kSharp];
    sharpWeights(k);
    for (int i = 0; i < kSharp * kSharp; ++i) weights[i] = k[i];
    CIImage *at = filter(@"CIExposureAdjust", image, @{kCIInputEVKey: @(kExposure)}).outputImage;
    at = filter(@"CIMedianFilter", edges(at), nil).outputImage;
    CIVector *(^row)(int) = ^(int i) { return [CIVector vectorWithX:kMatrix[i][0] Y:kMatrix[i][1] Z:kMatrix[i][2] W:0]; };
    at = filter(@"CIColorMatrix", at, @{@"inputRVector": row(0), @"inputGVector": row(1), @"inputBVector": row(2),
                                        @"inputBiasVector": [CIVector vectorWithX:kMatrix[0][3] Y:kMatrix[1][3] Z:kMatrix[2][3] W:0]}).outputImage;
    at = filter(@"CIConvolution7X7", edges(at), @{@"inputWeights": [CIVector vectorWithValues:weights count:kSharp * kSharp], @"inputBias": @0}).outputImage;
    at = filter(@"CIUnsharpMask", edges(at), @{kCIInputRadiusKey: @(kUnsharpRadius), kCIInputIntensityKey: @(kUnsharp)}).outputImage;
    at = filter(@"CIColorCube", at, @{@"inputCubeDimension": @(kCube), @"inputCubeData": cubeTable()}).outputImage;
    CIImage *soft = filter(@"CIGaussianBlur", edges(at), @{kCIInputRadiusKey: @(kSoft)}).outputImage;
    CIImage *slope = filter(@"CILinearGradient", nil, @{@"inputPoint0": [CIVector vectorWithX:0 Y:whole.size.height * kSoftFrom],
                                                        @"inputPoint1": [CIVector vectorWithX:0 Y:whole.size.height * kSoftTo],
                                                        @"inputColor0": [CIColor colorWithRed:1 green:1 blue:1], @"inputColor1": [CIColor colorWithRed:0 green:0 blue:0]}).outputImage;
    at = filter(@"CIBlendWithMask", soft, @{kCIInputBackgroundImageKey: at, kCIInputMaskImageKey: slope}).outputImage;
    return [at imageByCroppingToRect:whole];
}

// The same by the processors: three numbers a pixel, in linear light.
typedef struct { size_t width, height; float *v; } Light;

static Light light(size_t width, size_t height) { return (Light){width, height, malloc(width * height * 3 * sizeof(float))}; }
static long within(long at, size_t count) { return at < 0 ? 0 : at >= (long)count ? (long)count - 1 : at; }

static bool gauss(Light from, Light to, float sigma)     // from stays as it is
{
    const int reach = (int)ceilf(sigma * 3.2f), taps = 2 * reach + 1;
    float *k = malloc((size_t)taps * sizeof(float));
    Light half = light(from.width, from.height);
    if (!k || !half.v) return free(k), free(half.v), false;
    float sum = 0;
    for (int i = 0; i < taps; ++i) sum += k[i] = expf(-(float)((i - reach) * (i - reach)) / (2 * sigma * sigma));
    for (int i = 0; i < taps; ++i) k[i] /= sum;
    const size_t width = from.width, row = width * 3;
    rows(from.height, ^(size_t y) {
        float *line = malloc((width + (size_t)taps) * 3 * sizeof(float)), *out = half.v + y * row;
        const float *in = from.v + y * row;
        for (long x = -reach; x < (long)width + reach; ++x) memcpy(line + (x + reach) * 3, in + within(x, width) * 3, 3 * sizeof(float));
        memset(out, 0, row * sizeof(float));
        for (int i = 0; i < taps; ++i) {
            const float f = k[i], *a = line + i * 3;
            for (size_t x = 0; x < row; ++x) out[x] += f * a[x];
        }
        free(line);
    });
    rows(from.height, ^(size_t y) {
        float *out = to.v + y * row;
        memset(out, 0, row * sizeof(float));
        for (int i = 0; i < taps; ++i) {
            const float f = k[i], *a = half.v + (size_t)within((long)y + i - reach, from.height) * row;
            for (size_t x = 0; x < row; ++x) out[x] += f * a[x];
        }
    });
    free(k), free(half.v);
    return true;
}

static float middle(float *v)                // of nine
{
    for (int i = 0; i < 5; ++i) {
        int least = i;
        for (int j = i + 1; j < 9; ++j)
            if (v[j] < v[least]) least = j;
        const float t = v[i];
        v[i] = v[least], v[least] = t;
    }
    return v[4];
}

static void cubed(const float *table, float *p)       // between the eight entries around it
{
    float at[3];
    int low[3];
    for (int c = 0; c < 3; ++c) {
        const float x = MAX(0.f, MIN(1.f, p[c])) * (kCube - 1);
        low[c] = MIN((int)x, kCube - 2), at[c] = x - (float)low[c];
    }
    float out[3] = {0};
    for (int i = 0; i < 8; ++i) {
        const int r = low[0] + (i & 1), g = low[1] + (i >> 1 & 1), b = low[2] + (i >> 2);
        const float f = (i & 1 ? at[0] : 1 - at[0]) * (i >> 1 & 1 ? at[1] : 1 - at[1]) * (i >> 2 ? at[2] : 1 - at[2]);
        const float *e = table + ((b * kCube + g) * kCube + r) * 4;
        for (int c = 0; c < 3; ++c) out[c] += f * e[c];
    }
    memcpy(p, out, sizeof out);
}

static bool byProcessors(const uint8_t *bgra, size_t width, size_t height, uint8_t *rgba)
{
    Light a = light(width, height), b = light(width, height);
    NSData *cube = cubeTable();
    const float *table = cube.bytes;
    if (!a.v || !b.v) return free(a.v), free(b.v), false;
    const size_t row = width * 3;
    float linear[256], k[kSharp * kSharp], *weights = k, *light8 = linear;
    const float gain = exp2f(kExposure);
    for (int i = 0; i < 256; ++i) linear[i] = (i <= 10 ? i / 255.f / 12.92f : powf((i / 255.f + .055f) / 1.055f, 2.4f)) * gain;
    sharpWeights(k);
    rows(height, ^(size_t y) {                                          // exposure
        for (size_t x = 0; x < width; ++x)
            for (size_t c = 0; c < 3; ++c) a.v[y * row + x * 3 + c] = light8[bgra[(y * width + x) * 4 + 2 - c]];
    });
    rows(height, ^(size_t y) {                                          // the middle one of nine, then the colour matrix
        for (size_t x = 0; x < width; ++x) {
            float m[3];
            for (size_t c = 0; c < 3; ++c) {
                float v[9];
                for (int i = 0; i < 9; ++i) v[i] = a.v[(size_t)within((long)y + i / 3 - 1, height) * row + (size_t)within((long)x + i % 3 - 1, width) * 3 + c];
                m[c] = middle(v);
            }
            for (int c = 0; c < 3; ++c) b.v[y * row + x * 3 + (size_t)c] = kMatrix[c][0] * m[0] + kMatrix[c][1] * m[1] + kMatrix[c][2] * m[2] + kMatrix[c][3];
        }
    });
    rows(height, ^(size_t y) {                                          // 7 x 7
        float *line = malloc((width + kSharp) * 3 * sizeof(float)), *out = a.v + y * row;
        memset(out, 0, row * sizeof(float));
        for (int ky = 0; ky < kSharp; ++ky) {
            const float *in = b.v + (size_t)within((long)y + ky - kSharp / 2, height) * row;
            for (long x = -(kSharp / 2); x < (long)width + kSharp / 2; ++x) memcpy(line + (x + kSharp / 2) * 3, in + within(x, width) * 3, 3 * sizeof(float));
            for (int kx = 0; kx < kSharp; ++kx) {
                const float f = weights[ky * kSharp + kx], *from = line + kx * 3;
                for (size_t x = 0; x < row; ++x) out[x] += f * from[x];
            }
        }
        free(line);
    });
    bool done = gauss(a, b, kUnsharpRadius);                            // the unsharp mask, then the table
    if (done) rows(height, ^(size_t y) {
        for (size_t x = 0; x < width; ++x) {
            float *p = a.v + y * row + x * 3;
            const float *q = b.v + y * row + x * 3;
            for (int c = 0; c < 3; ++c) p[c] += (p[c] - q[c]) * kUnsharp;
            cubed(table, p);
        }
    });
    done = done && gauss(a, b, kSoft);                                  // the soft one, mixed in from the middle down; row 0 is the picture's top
    if (done) rows(height, ^(size_t y) {
        const float up = ((float)(height - 1 - y) + .5f) / (float)height, share = MAX(0.f, MIN(1.f, (kSoftTo - up) / (kSoftTo - kSoftFrom)));
        for (size_t x = 0; x < width; ++x) {
            for (size_t c = 0; c < 3; ++c) {
                const size_t at = y * row + x * 3 + c;
                const float v = MAX(0.f, MIN(1.f, a.v[at] + (b.v[at] - a.v[at]) * share));
                rgba[(y * width + x) * 4 + c] = (uint8_t)((v <= .0031308f ? v * 12.92f : 1.055f * powf(v, 1 / 2.4f) - .055f) * 255 + .5f);
            }
            rgba[(y * width + x) * 4 + 3] = 255;
        }
    });
    free(a.v), free(b.v);
    return done;
}

static NSString *render(CIContext *context, CIImage *image, CGRect whole, NSMutableData *into, double *ms, double *gpu)
{
    const size_t width = (size_t)whole.size.width, height = (size_t)whole.size.height;
    memset(into.mutableBytes, 0xa5, into.length);
    CIRenderDestination *to = [[CIRenderDestination alloc] initWithBitmapData:into.mutableBytes width:width height:height bytesPerRow:width * 4 format:kCIFormatRGBA8];
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    to.colorSpace = space;
    CGColorSpaceRelease(space);
    NSError *error = nil;
    const double from = workNow();
    CIRenderTask *task = [context startTaskToRender:image fromRect:whole toDestination:to atPoint:CGPointZero error:&error];
    CIRenderInfo *info = [task waitUntilCompletedAndReturnError:&error];
    *ms = workNow() - from;
    if (info && gpu) *gpu = info.kernelExecutionTime * 1e3;
    return info && !error ? nil : [NSString stringWithFormat:@"Core Image: %@", error.localizedDescription ?: @"no result"];
}

WorkResult workCoreImage(Work *w)
{
    WorkResult r = {0};
    const size_t width = w.quick ? 3000 : 6000, height = w.quick ? 2000 : 4000;
    const CGRect whole = CGRectMake(0, 0, width, height);
    CIImage *image = w.kept[@"scene"];
    NSString *why = nil;
    if (!image) {
        NSData *pixels = scene(width, height);
        if (!pixels) return WORK_FAIL(r, false, "no memory for the picture");
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        image = [CIImage imageWithBitmapData:pixels bytesPerRow:width * 4 size:whole.size format:kCIFormatBGRA8 colorSpace:space];
        CGColorSpaceRelease(space);
        NSMutableData *right = [NSMutableData dataWithLength:width * height * 4];
        const double from = workNow();
        if (!image || !right || !byProcessors(pixels.bytes, width, height, right.mutableBytes)) return WORK_FAIL(r, false, "no memory for the processors' picture");
        const double took = workNow() - from;
        w.kept[@"scene"] = image, w.kept[@"scene right"] = right, w.kept[@"scene ms"] = @(took);
        w.kept[@"scene context"] = [CIContext contextWithMTLCommandQueue:w.queue options:@{kCIContextCacheIntermediates: @NO}];
        w.kept[@"scene got"] = [NSMutableData dataWithLength:width * height * 4];
    }
    NSMutableData *got = w.kept[@"scene got"], *right = w.kept[@"scene right"];
    if ((why = render(w.kept[@"scene context"], worked(image, whole), whole, got, &r.ms, &r.gpu))) return WORK_FAIL(r, true, "%s", why.UTF8String);
    if (WORK_SPOIL("coreimage")) memset((uint8_t *)got.mutableBytes + width * 4 * (height / 2) + 4000, 0, 256);
    enum { kAllowed = 8 };
    const WorkBytes seen = work_compare_bytes(got.bytes, right.bytes, got.length, kAllowed);
    r.right = seen.over * 100000 <= seen.values;
    snprintf(r.text, sizeof r.text, "%.0f megapixels, 8 filters; at most %u of 255 apart, %llu of %llu values by more than %u; the processors took %.0f ms", width * height / 1e6, seen.most, seen.over,
             seen.values, kAllowed, [w.kept[@"scene ms"] doubleValue]);
    return r;
}

// ---- MPS convolutions ---------------------------------------------------------------------------------------------------------------------
// Whole numbers in and whole weights: whatever way MPS adds them up, the result is exact, also in half precision (never above 2048).

enum { kSide9 = 9, kDeep = 32 };

@interface WorkWeights : NSObject <MPSCNNConvolutionDataSource>
@property (nonatomic, strong) NSData *values;       // output, row, column, input
@end
@implementation WorkWeights
- (MPSDataType)dataType { return MPSDataTypeFloat32; }
- (MPSCNNConvolutionDescriptor *)descriptor
{
    MPSCNNConvolutionDescriptor *d = [MPSCNNConvolutionDescriptor cnnConvolutionDescriptorWithKernelWidth:3 kernelHeight:3 inputFeatureChannels:kDeep outputFeatureChannels:kDeep];
    d.strideInPixelsX = d.strideInPixelsY = 1;
    return d;
}
- (void *)weights { return (void *)self.values.bytes; }
- (float *)biasTerms { return NULL; }
- (BOOL)load { return YES; }
- (void)purge {}
- (NSString *)label { return @"baldur-workbench"; }
- (id)copyWithZone:(NSZone *)zone { (void)zone; return self; }
@end

// The picture kernel: a 9 x 9 one without any symmetry, so a turned or shifted one is seen.
static void kernel9(float *k)
{
    for (int i = 0; i < kSide9 * kSide9; ++i) k[i] = (float)((int)(work_start((uint32_t)i, 2) >> 29) - 3);
}

static NSData *convolved9(const float *in, size_t side)        // RGBA numbers, the edge's pixels repeated
{
    NSMutableData *data = [NSMutableData dataWithLength:side * side * 16];
    float *out = data.mutableBytes, k[kSide9 * kSide9], *weights = k;
    kernel9(k);
    rows(side, ^(size_t y) {
        float *line = calloc((side + kSide9) * 4, sizeof(float));
        for (int ky = 0; ky < kSide9; ++ky) {
            const long from = MAX(0, MIN((long)side - 1, (long)y + ky - kSide9 / 2));
            for (long x = 0; x < (long)side + kSide9 - 1; ++x)
                memcpy(line + x * 4, in + ((size_t)from * side + (size_t)MAX(0, MIN((long)side - 1, x - kSide9 / 2))) * 4, 16);
            for (int kx = 0; kx < kSide9; ++kx) {
                const float f = weights[ky * kSide9 + kx], *a = line + kx * 4;
                float *to = out + y * side * 4;
                for (size_t i = 0; i < side * 4; ++i) to[i] += f * a[i];
            }
        }
        free(line);
    });
    return data;
}

static NSData *convolvedDeep(const __fp16 *in, const float *weights, size_t side)      // height, width, channel; zeros around it
{
    NSMutableData *data = [NSMutableData dataWithLength:side * side * kDeep * 4];
    float *out = data.mutableBytes;
    rows(side, ^(size_t y) {
        for (size_t x = 0; x < side; ++x) {
            float all[kDeep] = {0};
            for (long ky = -1; ky <= 1; ++ky)
                for (long kx = -1; kx <= 1; ++kx) {
                    const long sy = (long)y + ky, sx = (long)x + kx;
                    if (sy < 0 || sx < 0 || sy >= (long)side || sx >= (long)side) continue;
                    const __fp16 *a = in + ((size_t)sy * side + (size_t)sx) * kDeep;
                    for (int o = 0; o < kDeep; ++o) {
                        const float *f = weights + ((o * 3 + ky + 1) * 3 + kx + 1) * kDeep;
                        int sum = 0;                                   // whole numbers: the compiler may add them in any order
                        for (int i = 0; i < kDeep; ++i) sum += (int)f[i] * (int)a[i];
                        all[o] += (float)sum;
                    }
                }
            memcpy(out + (y * side + x) * kDeep, all, sizeof all);
        }
    });
    return data;
}

WorkResult workConvolution(Work *w)
{
    WorkResult r = {0};
    if (!MPSSupportsMTLDevice(w.device)) return WORK_FAIL(r, false, "MPS says it does not support this GPU");
    const size_t side = w.quick ? 1024 : 2048, deep = w.quick ? 256 : 512;
    const unsigned times = w.quick ? 10 : 60;
    id<MTLTexture> in = w.kept[@"mps in"], out = w.kept[@"mps out"];
    MPSImage *deepIn = w.kept[@"mps deep in"], *deepOut = w.kept[@"mps deep out"];
    MPSImageConvolution *wide = w.kept[@"mps wide"];
    MPSCNNConvolution *net = w.kept[@"mps net"];
    if (!in) {
        NSMutableData *numbers = [NSMutableData dataWithLength:side * side * 16], *many = [NSMutableData dataWithLength:deep * deep * kDeep * 2];
        NSMutableData *weights = [NSMutableData dataWithLength:kDeep * 9 * kDeep * 4];
        float *n = numbers.mutableBytes, *f = weights.mutableBytes, k[kSide9 * kSide9];
        __fp16 *m = many.mutableBytes;
        for (size_t i = 0; i < side * side * 4; ++i) n[i] = (float)(work_start((uint32_t)i, 1) >> 24);
        for (size_t i = 0; i < deep * deep * kDeep; ++i) m[i] = (__fp16)(work_start((uint32_t)i, 4) >> 30);          // 0 to 3
        for (size_t i = 0; i < kDeep * 9 * kDeep; ++i) f[i] = (float)((int)(work_start((uint32_t)i, 6) >> 30) % 3 - 1);  // -1 to 1
        kernel9(k);
        MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float width:side height:side mipmapped:NO];
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
        d.storageMode = MTLStorageModeShared;
        in = [w.device newTextureWithDescriptor:d], out = [w.device newTextureWithDescriptor:d];
        [in replaceRegion:MTLRegionMake2D(0, 0, side, side) mipmapLevel:0 withBytes:n bytesPerRow:side * 16];
        wide = [[MPSImageConvolution alloc] initWithDevice:w.device kernelWidth:kSide9 kernelHeight:kSide9 weights:k];
        wide.edgeMode = MPSImageEdgeModeClamp;
        MPSImageDescriptor *shape = [MPSImageDescriptor imageDescriptorWithChannelFormat:MPSImageFeatureChannelFormatFloat16 width:deep height:deep featureChannels:kDeep];
        shape.storageMode = MTLStorageModeShared;
        deepIn = [[MPSImage alloc] initWithDevice:w.device imageDescriptor:shape], deepOut = [[MPSImage alloc] initWithDevice:w.device imageDescriptor:shape];
        [deepIn writeBytes:m dataLayout:MPSDataLayoutHeightxWidthxFeatureChannels imageIndex:0];
        WorkWeights *source = [WorkWeights new];
        source.values = weights;
        net = [[MPSCNNConvolution alloc] initWithDevice:w.device weights:source];
        net.edgeMode = MPSImageEdgeModeZero;
        if (!in || !out || !wide || !deepIn || !deepOut || !net) return WORK_FAIL(r, false, "MPS makes no convolution or no picture");
        w.kept[@"mps right"] = convolved9(n, side), w.kept[@"mps deep right"] = convolvedDeep(m, f, deep);
        w.kept[@"mps in"] = in, w.kept[@"mps out"] = out, w.kept[@"mps deep in"] = deepIn, w.kept[@"mps deep out"] = deepOut;
        w.kept[@"mps wide"] = wide, w.kept[@"mps net"] = net;
    }
    NSMutableData *got = [NSMutableData dataWithLength:side * side * 16], *gotDeep = [NSMutableData dataWithLength:deep * deep * kDeep * 2];
    [out replaceRegion:MTLRegionMake2D(0, 0, side, side) mipmapLevel:0 withBytes:got.bytes bytesPerRow:side * 16];      // nothing of the round before
    [deepOut writeBytes:gotDeep.bytes dataLayout:MPSDataLayoutHeightxWidthxFeatureChannels imageIndex:0];
    NSString *why = nil;
    const double from = workNow();
    for (unsigned i = 0; i < times && !why; ++i) @autoreleasepool {
        id<MTLCommandBuffer> buffer = [w.queue commandBuffer];
        [wide encodeToCommandBuffer:buffer sourceTexture:in destinationTexture:out];
        [net encodeToCommandBuffer:buffer sourceImage:deepIn destinationImage:deepOut];
        why = workFinish(buffer, 20, &r.gpu);
    }
    r.ms = workNow() - from;
    if (why) return WORK_FAIL(r, true, "%s", why.UTF8String);
    [out getBytes:got.mutableBytes bytesPerRow:side * 16 fromRegion:MTLRegionMake2D(0, 0, side, side) mipmapLevel:0];
    [deepOut readBytes:gotDeep.mutableBytes dataLayout:MPSDataLayoutHeightxWidthxFeatureChannels imageIndex:0];
    const size_t values = deep * deep * kDeep;
    if (WORK_SPOIL("mps")) ((float *)got.mutableBytes)[side * 7 + 1] += 1;
    float *full = malloc(values * 4);
    if (!full) return WORK_FAIL(r, false, "no memory");
    for (size_t i = 0; i < values; ++i) full[i] = ((const __fp16 *)gotDeep.bytes)[i];
    const WorkFloats a = work_compare_floats(got.bytes, ((NSData *)w.kept[@"mps right"]).bytes, side * side * 4, 0.01);
    const WorkFloats b = work_compare_floats(full, ((NSData *)w.kept[@"mps deep right"]).bytes, values, 0.01);
    free(full);
    r.right = !a.over && !b.over;
    snprintf(r.text, sizeof r.text, "%u times: 9 x 9 over %zu x %zu, %llu of %llu values wrong, at most %.4g off; 3 x 3 with %u channels over %zu x %zu, %llu of %llu wrong, at most %.4g off",
             times, side, side, a.over, a.values, a.most, kDeep, deep, deep, b.over, b.values, b.most);
    return r;
}

// ---- faces --------------------------------------------------------------------------------------------------------------------------------
// Drawn, nobody's: ovals, shading, two eyes, a nose and a mouth. Good enough for the detector, which is all that counts.

static void shade(CGContextRef c, CGPoint at, CGFloat radius, const CGFloat *inner, const CGFloat *outer)
{
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    const CGFloat parts[8] = {inner[0], inner[1], inner[2], inner[3], outer[0], outer[1], outer[2], outer[3]}, stops[2] = {0, 1};
    CGGradientRef g = CGGradientCreateWithColorComponents(space, parts, stops, 2);
    CGContextDrawRadialGradient(c, g, at, 0, at, radius, kCGGradientDrawsAfterEndLocation);
    CGGradientRelease(g);
    CGColorSpaceRelease(space);
}

static void oval(CGContextRef c, CGFloat x, CGFloat y, CGFloat w, CGFloat h, CGFloat r, CGFloat g, CGFloat b, CGFloat a)
{
    CGContextSetRGBFillColor(c, r, g, b, a);
    CGContextFillEllipseInRect(c, CGRectMake(x - w / 2, y - h / 2, w, h));
}

static void face(CGContextRef c, CGFloat x, CGFloat y, CGFloat s, CGFloat tone)       // s: from chin to hair line
{
    CGContextSaveGState(c);
    CGContextTranslateCTM(c, x, y);
    CGContextScaleCTM(c, s, s);
    const CGFloat light[4] = {.95 * tone, .76 * tone, .64 * tone, 1}, dark[4] = {.70 * tone, .48 * tone, .38 * tone, 1};
    CGContextSetRGBFillColor(c, .25, .32, .45, 1);                                    // shoulders
    CGContextFillEllipseInRect(c, CGRectMake(-.95, -1.5, 1.9, 1.0));
    CGContextSetRGBFillColor(c, dark[0], dark[1], dark[2], 1);                        // neck
    CGContextFillRect(c, CGRectMake(-.17, -.75, .34, .4));
    oval(c, 0, .12, .92, 1.12, .16, .11, .08, 1);                                     // hair
    CGContextSaveGState(c);
    CGContextAddEllipseInRect(c, CGRectMake(-.37, -.53, .74, 1.02));
    CGContextClip(c);
    shade(c, CGPointMake(-.06, .06), .62, light, dark);
    CGContextRestoreGState(c);
    oval(c, 0, .47, .66, .26, .16, .11, .08, 1);                                      // fringe
    for (int side = -1; side <= 1; side += 2) {
        const CGFloat ex = side * .155;
        const CGFloat hollow[4] = {.45 * tone, .30 * tone, .25 * tone, .55}, none[4] = {.45 * tone, .30 * tone, .25 * tone, 0};
        CGContextSaveGState(c);
        CGContextAddEllipseInRect(c, CGRectMake(ex - .12, .0, .24, .17));
        CGContextClip(c);
        shade(c, CGPointMake(ex, .08), .12, hollow, none);
        CGContextRestoreGState(c);
        oval(c, ex, .075, .15, .068, .96, .95, .93, 1);
        oval(c, ex, .077, .068, .068, .28, .19, .11, 1);
        oval(c, ex, .077, .032, .032, .02, .02, .02, 1);
        oval(c, ex + .012, .09, .012, .012, 1, 1, 1, 1);
        CGContextSetRGBStrokeColor(c, .15, .09, .07, 1);
        CGContextSetLineWidth(c, .014);
        CGContextAddArc(c, ex, .035, .085, .6, M_PI - .6, 0);                         // upper lid
        CGContextStrokePath(c);
        CGContextSetLineWidth(c, .034);
        CGContextAddArc(c, ex, .02, .165, .95, M_PI - .95, 0);                        // brow
        CGContextStrokePath(c);
        oval(c, side * .04, -.135, .034, .02, .32 * tone, .16 * tone, .12 * tone, .9);  // nostril
        oval(c, side * .22, -.13, .17, .13, .92 * tone, .50 * tone, .45 * tone, .22);   // cheek
    }
    const CGFloat ridge[4] = {1 * tone, .85 * tone, .74 * tone, .7}, clear[4] = {1 * tone, .85 * tone, .74 * tone, 0};
    CGContextSaveGState(c);
    CGContextAddEllipseInRect(c, CGRectMake(-.05, -.13, .1, .24));
    CGContextClip(c);
    shade(c, CGPointMake(-.01, -.06), .1, ridge, clear);
    CGContextRestoreGState(c);
    CGContextSetRGBStrokeColor(c, .5 * tone, .3 * tone, .24 * tone, .8);
    CGContextSetLineWidth(c, .012);
    CGContextAddArc(c, 0, -.105, .062, M_PI + .5, -.5, 0);                            // under the nose
    CGContextStrokePath(c);
    oval(c, 0, -.27, .25, .075, .70 * tone, .30 * tone, .29 * tone, 1);               // lips
    CGContextSetRGBStrokeColor(c, .35 * tone, .11 * tone, .11 * tone, 1);
    CGContextSetLineWidth(c, .012);
    CGContextMoveToPoint(c, -.12, -.262);
    CGContextAddQuadCurveToPoint(c, 0, -.285, .12, -.262);
    CGContextStrokePath(c);
    oval(c, 0, -.335, .15, .02, .55 * tone, .36 * tone, .29 * tone, .5);              // shadow under them
    CGContextRestoreGState(c);
}

CGImageRef workFacePicture(void) CF_RETURNS_RETAINED;
CGImageRef workFacePicture(void)
{
    const size_t width = 3000, height = 2000;
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c = CGBitmapContextCreate(NULL, width, height, 8, width * 4, space, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(space);
    if (!c) return NULL;
    const CGFloat near[4] = {.72, .78, .80, 1}, far[4] = {.36, .44, .50, 1};
    shade(c, CGPointMake(width * .5, height * .6), width * .6, near, far);
    face(c, 620, 1000, 820, 1);
    face(c, 1560, 1130, 620, .82);
    face(c, 2380, 960, 900, .93);
    CGImageRef made = CGBitmapContextCreateImage(c);
    CGContextRelease(c);
    return made;
}

static NSArray<VNFaceObservation *> *look(CGImageRef picture, Class kind, unsigned times, double *ms, NSString **why)
{
    NSArray<VNFaceObservation *> *found = nil;
    const double from = workNow();
    for (unsigned i = 0; i < times; ++i) @autoreleasepool {
        VNDetectFaceRectanglesRequest *request = [VNDetectFaceRectanglesRequest new];
        NSError *error = nil;
        NSDictionary<VNComputeStage, NSArray<id<MLComputeDeviceProtocol>> *> *can = [request supportedComputeStageDevicesAndReturnError:&error];
        bool chosen = false;
        for (VNComputeStage stage in can)
            for (id<MLComputeDeviceProtocol> device in can[stage])
                if ([(id)device isKindOfClass:kind]) {
                    [request setComputeDevice:device forComputeStage:stage];
                    chosen |= [stage isEqualToString:VNComputeStageMain];
                    break;
                }
        if (!chosen) {
            *why = [NSString stringWithFormat:@"Vision does not offer %@ for this", kind == MLGPUComputeDevice.class ? @"the GPU" : @"the processors"];
            return nil;
        }
        VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCGImage:picture options:@{}];
        if (![handler performRequests:@[request] error:&error]) {
            *why = [NSString stringWithFormat:@"Vision: %@", error.localizedDescription ?: @"failed without a reason"];
            return nil;
        }
        found = [request.results sortedArrayUsingComparator:^NSComparisonResult(VNFaceObservation *a, VNFaceObservation *b) {
            return a.boundingBox.origin.x < b.boundingBox.origin.x ? NSOrderedAscending : NSOrderedDescending;
        }];
    }
    *ms = workNow() - from;
    return found ?: @[];
}

WorkResult workFaces(Work *w)
{
    WorkResult r = {0};
    const unsigned times = w.quick ? 5 : 40;
    NSString *why = nil;
    if (!w.kept[@"faces"]) {
        id picture = CFBridgingRelease(workFacePicture());
        double took = 0;
        NSArray *right = picture ? look((__bridge CGImageRef)picture, MLCPUComputeDevice.class, 1, &took, &why) : nil;
        if (!right) return WORK_FAIL(r, false, "the processors' own look failed: %s", (why ?: @"no picture").UTF8String);
        w.kept[@"faces"] = picture, w.kept[@"faces right"] = right;
    }
    CGImageRef picture = (__bridge CGImageRef)w.kept[@"faces"];
    NSArray<VNFaceObservation *> *right = w.kept[@"faces right"], *got = look(picture, MLGPUComputeDevice.class, times, &r.ms, &why);
    if (!got) return WORK_FAIL(r, ![why containsString:@"offer"], "%s", why.UTF8String);
    if (WORK_SPOIL("faces")) got = [got subarrayWithRange:NSMakeRange(0, got.count - 1)];
    double least = got.count ? 1 : 0, sure = 0;
    for (NSUInteger i = 0; i < MIN(got.count, right.count); ++i) {
        const CGRect a = got[i].boundingBox, b = right[i].boundingBox, both = CGRectIntersection(a, b);
        const double shared = CGRectIsNull(both) ? 0 : both.size.width * both.size.height;
        least = MIN(least, shared / (a.size.width * a.size.height + b.size.width * b.size.height - shared));
        sure = MAX(sure, fabs(got[i].confidence - right[i].confidence));
    }
    // Vision scales the picture differently for the two. On a Mac with an M3, where both are right, the boxes share 93 % of their area at the least and
    // the confidences are 0.002 apart, the same in every run. This check is the coarse one: it sees a detector gone wrong, not a small mistake.
    r.right = right.count == 3 && got.count == right.count && least >= 0.8 && sure <= 0.05;
    snprintf(r.text, sizeof r.text, "%u times; %lu faces of 3, the processors see %lu; boxes share %.0f %% of their area at the least, confidences at most %.3f apart", times, got.count,
             right.count, least * 100, sure);
    return r;
}
