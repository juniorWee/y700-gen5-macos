// SPDX-License-Identifier: BSD-2-Clause-Patent
// The tests that are nothing but compute kernels: one long dispatch of 3 s and one of 8 s, the work of the first in short pieces, and SIMD groups.
#import "Work.h"

static NSString *const kSource = @R"(
#include <metal_stdlib>
using namespace metal;

struct Steps { uint a, c, count; };

// Eight chains a thread. The factors come from a buffer, so no compiler can draw steps together.
kernel void steps(constant Steps &s [[buffer(0)]], device uint4 *state [[buffer(1)]], uint id [[thread_position_in_grid]])
{
    uint4 x = state[2 * id], y = state[2 * id + 1];
    for (uint i = 0; i < s.count; ++i) {
        x = x * s.a + s.c;
        y = y * s.a + s.c;
    }
    state[2 * id] = x;
    state[2 * id + 1] = y;
}

// What each lane says about itself, and what its group calculated: the processors put the groups together again and compare.
kernel void lanes_as_told(device const uint *in [[buffer(0)]], device uint4 *out [[buffer(1)]], uint id [[thread_position_in_grid]],
                          uint lane [[thread_index_in_simdgroup]], uint lanes [[threads_per_simdgroup]], uint group [[simdgroup_index_in_threadgroup]],
                          uint team [[threadgroup_position_in_grid]])
{
    const uint v = in[id];
    out[3 * id] = uint4(lane, lanes, group, team);
    out[3 * id + 1] = uint4(simd_sum(v), simd_prefix_exclusive_sum(v), simd_max(v), simd_xor(v));
    out[3 * id + 2] = uint4(simd_broadcast_first(v), simd_shuffle(v, ushort(lanes - 1 - lane)), simd_prefix_inclusive_sum(v), simd_or(v));
}

// The sum of 256 numbers written as Apple's own libraries write it: a SIMD group has 32 lanes, eight of them are a threadgroup.
kernel void lanes_of_32(device const uint *in [[buffer(0)]], device uint *out [[buffer(1)]], threadgroup uint *sums [[threadgroup(0)]],
                        uint mine [[thread_index_in_threadgroup]], uint team [[threadgroup_position_in_grid]], uint lane [[thread_index_in_simdgroup]],
                        uint group [[simdgroup_index_in_threadgroup]])
{
    const uint sum = simd_sum(in[team * 256 + group * 32 + lane]);
    if (lane == 0) sums[group] = sum;
    threadgroup_barrier(mem_flags::mem_threadgroup);
    if (mine == 0) {
        uint all = 0;
        for (uint i = 0; i < 8; ++i) all += sums[i];
        out[team] = all;
    }
}
)";

static NSString *const kMatrixSource = @R"(
#include <metal_stdlib>
using namespace metal;

// One product of two 8 x 8 matrices a SIMD group, as MPS and Core ML do large ones.
kernel void lanes_matrix(device const float *a [[buffer(0)]], device const float *b [[buffer(1)]], device float *out [[buffer(2)]],
                         uint team [[threadgroup_position_in_grid]], uint group [[simdgroup_index_in_threadgroup]])
{
    if (group) return;
    simdgroup_float8x8 x, y;
    simdgroup_load(x, a + team * 64, 8);
    simdgroup_load(y, b + team * 64, 8);
    simdgroup_store(x * y, out + team * 64, 8);
}
)";

@implementation Work
- (instancetype)init
{
    if ((self = [super init])) _kept = [NSMutableDictionary new];
    return self;
}
@end

NSString *workFinish(id<MTLCommandBuffer> buffer, double seconds, double *gpu)
{
    if (!buffer) return @"no command buffer";
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [buffer addCompletedHandler:^(id<MTLCommandBuffer> b) { (void)b; dispatch_semaphore_signal(done); }];
    [buffer commit];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(seconds * NSEC_PER_SEC))))
        return [NSString stringWithFormat:@"no answer from the GPU within %.0f s", seconds];
    if (buffer.status != MTLCommandBufferStatusCompleted || buffer.error)
        return [NSString stringWithFormat:@"the GPU reports an error: %@", buffer.error.localizedDescription ?: @"without a reason"];
    const double took = (buffer.GPUEndTime - buffer.GPUStartTime) * 1e3;
    if (gpu && took > 0 && took < 1e6) *gpu += took;
    return nil;
}

id<MTLComputePipelineState> workPipeline(Work *w, NSString *name, NSString **why)
{
    NSString *key = [@"pipeline " stringByAppendingString:name];
    id<MTLComputePipelineState> made = w.kept[key];
    if (made) return made;
    NSError *error = nil;
    const bool matrix = [name isEqualToString:@"lanes_matrix"];
    id<MTLLibrary> library = matrix ? nil : w.library;
    if (!library) library = [w.device newLibraryWithSource:matrix ? kMatrixSource : kSource options:nil error:&error];
    if (library && !matrix) w.library = library;
    id<MTLFunction> function = [library newFunctionWithName:name];
    made = function ? [w.device newComputePipelineStateWithFunction:function error:&error] : nil;
    if (made) w.kept[key] = made;
    else if (why) *why = [NSString stringWithFormat:@"%@ does not compile: %@", name, error.localizedDescription ?: @"without a reason"];
    return made;
}

// ---- the long kernels ---------------------------------------------------------------------------------------------------------------------

static const WorkStep kStep = {1664525u, 1013904223u};
enum { kThreads = 1 << 18 };

// steps in one dispatch or, with pieces, one after the other in as many command buffers.
static NSString *steps(Work *w, id<MTLBuffer> state, uint32_t count, uint32_t pieces, double seconds, double *gpu)
{
    NSString *why = nil;
    id<MTLComputePipelineState> pipeline = workPipeline(w, @"steps", &why);
    if (!pipeline) return why;
    uint32_t left = count;
    for (uint32_t i = 0; i < pieces; ++i) @autoreleasepool {
        const uint32_t now = i + 1 == pieces ? left : count / pieces, values[3] = {kStep.a, kStep.c, now};
        left -= now;
        id<MTLCommandBuffer> buffer = [w.queue commandBuffer];
        id<MTLComputeCommandEncoder> encoder = [buffer computeCommandEncoder];
        [encoder setComputePipelineState:pipeline];
        [encoder setBytes:values length:sizeof values atIndex:0];
        [encoder setBuffer:state offset:0 atIndex:1];
        [encoder dispatchThreads:MTLSizeMake(kThreads, 1, 1) threadsPerThreadgroup:MTLSizeMake(MIN((NSUInteger)256, pipeline.maxTotalThreadsPerThreadgroup), 1, 1)];
        [encoder endEncoding];
        if ((why = workFinish(buffer, seconds, gpu))) return pieces > 1 ? [NSString stringWithFormat:@"piece %u of %u: %@", i + 1, pieces, why] : why;
    }
    return nil;
}

static id<MTLBuffer> start(Work *w)
{
    id<MTLBuffer> state = w.kept[@"state"];
    if (!state) {
        state = [w.device newBufferWithLength:kThreads * 32 options:MTLResourceStorageModeShared];
        if (state) w.kept[@"state"] = state;
    }
    uint32_t *at = state.contents;
    if (at) for (uint32_t i = 0; i < kThreads * 8; ++i) at[i] = work_start(i / 8, i % 8);
    return state;
}

// How many steps a thread can do in a second, measured once with short dispatches: 0.15 s at the most.
static double speed(Work *w, NSString **why)
{
    NSNumber *known = w.kept[@"speed"];
    if (known) return known.doubleValue;
    double rate = 0;
    for (uint32_t count = 1024; count < 1u << 30;) {
        double gpu = 0;
        id<MTLBuffer> state = start(w);
        const double from = workNow();
        if ((*why = state ? steps(w, state, count, 1, 20, &gpu) : @"no memory for the threads")) return 0;
        const double took = gpu > 0 ? gpu : workNow() - from;
        rate = count / took * 1e3;
        if (took >= 90) break;
        const double next = took < 4 ? count * 8.0 : rate * 0.15;       // the first ones also wake the clock
        count = next <= count ? count + 1 : (uint32_t)next;
    }
    w.kept[@"speed"] = @(rate);
    return rate;
}

static WorkResult longWork(Work *w, double seconds, uint32_t pieces)
{
    WorkResult r = {0};
    NSString *why = nil;
    const double rate = speed(w, &why);
    if (why) return WORK_FAIL(r, true, "while measuring its speed: %s", why.UTF8String);
    const double wanted = rate * seconds;
    if (!(wanted >= 1 && wanted < 4e9)) return WORK_FAIL(r, false, "a speed of %.0f steps a second makes no sense", rate);
    const uint32_t count = (uint32_t)wanted;
    id<MTLBuffer> state = start(w);
    if (!state) return WORK_FAIL(r, false, "no memory for the threads");
    const double from = workNow();
    const bool spoiled = pieces > 1 ? WORK_SPOIL("slices") : seconds > 5 || (w.quick && seconds > 1) ? WORK_SPOIL("kernel8") : WORK_SPOIL("kernel3");
    why = steps(w, state, count - spoiled, pieces, pieces > 1 ? 10 : seconds * 4 + 10, &r.gpu);
    r.ms = workNow() - from;
    const WorkLong seen = work_check_long(state.contents, kThreads, kStep, count);
    r.rate = count / (r.gpu > 0 ? r.gpu : r.ms) * kThreads * 8 / 1e3;
    if (why) return WORK_FAIL(r, true, "%s; %u of %u threads wrong, %u of them never ran", why.UTF8String, seen.wrong, seen.threads, seen.untouched);
    r.right = !seen.wrong;
    r.lost = seen.wrong != 0;            // no error, but a part of the work is missing: that is how a restarted GPU looks from here
    snprintf(r.text, sizeof r.text, "%s of %u steps, %u of %u threads wrong%s", pieces > 1 ? "pieces" : "one dispatch", count, seen.wrong, seen.threads,
             seen.untouched ? [NSString stringWithFormat:@", %u never ran", seen.untouched].UTF8String : "");
    return r;
}

WorkResult workSlices(Work *w) { return longWork(w, w.quick ? 0.6 : 3, w.quick ? 12 : 60); }
WorkResult workThree(Work *w) { return longWork(w, w.quick ? 0.6 : 3, 1); }
WorkResult workEight(Work *w) { return longWork(w, w.quick ? 1.2 : 8, 1); }

// ---- SIMD groups --------------------------------------------------------------------------------------------------------------------------

enum { kTeam = 256, kTeams = 4096 };

static NSString *lanes(Work *w, NSString *name, NSArray<id<MTLBuffer>> *buffers, NSUInteger team, NSUInteger scratch, double *gpu, NSUInteger *width)
{
    NSString *why = nil;
    id<MTLComputePipelineState> pipeline = workPipeline(w, name, &why);
    if (!pipeline) return why;
    *width = pipeline.threadExecutionWidth;
    if (pipeline.maxTotalThreadsPerThreadgroup < team) return [NSString stringWithFormat:@"%@ takes %lu threads a group only", name, pipeline.maxTotalThreadsPerThreadgroup];
    id<MTLCommandBuffer> buffer = [w.queue commandBuffer];
    id<MTLComputeCommandEncoder> encoder = [buffer computeCommandEncoder];
    [encoder setComputePipelineState:pipeline];
    for (NSUInteger i = 0; i < buffers.count; ++i) [encoder setBuffer:buffers[i] offset:0 atIndex:i];
    if (scratch) [encoder setThreadgroupMemoryLength:scratch atIndex:0];
    [encoder dispatchThreadgroups:MTLSizeMake(kTeams, 1, 1) threadsPerThreadgroup:MTLSizeMake(team, 1, 1)];
    [encoder endEncoding];
    return workFinish(buffer, 20, gpu);
}

static uint32_t wrongAsTold(const uint32_t *in, const uint32_t *out)
{
    uint32_t wrong = 0;
    for (uint32_t team = 0; team < kTeams; ++team) {
        const uint32_t *all = out + team * kTeam * 12;
        bool right = true;
        // Who is where, as the lanes themselves say. Two in one place, or a place nobody has: wrong already.
        static uint32_t place[kTeam][kTeam];
        memset(place, 0xff, sizeof place);
        const uint32_t width = all[1];
        right &= width > 0 && width <= kTeam && kTeam % width == 0;
        for (uint32_t i = 0; right && i < kTeam; ++i) {
            const uint32_t *me = all + i * 12;
            if (me[0] >= width || me[1] != width || me[2] >= kTeam / width || me[3] != team || place[me[2]][me[0]] != UINT32_MAX) right = false;
            else place[me[2]][me[0]] = i;
        }
        for (uint32_t group = 0; right && group < kTeam / width; ++group) {
            uint32_t sum = 0, most = 0, differ = 0, any = 0;
            for (uint32_t lane = 0; lane < width; ++lane) {
                const uint32_t v = in[team * kTeam + place[group][lane]];
                sum += v, most = v > most ? v : most, differ ^= v, any |= v;
            }
            for (uint32_t lane = 0, before = 0; lane < width; ++lane) {
                const uint32_t v = in[team * kTeam + place[group][lane]], *me = all + place[group][lane] * 12;
                right &= me[4] == sum && me[5] == before && me[6] == most && me[7] == differ && me[8] == in[team * kTeam + place[group][0]] &&
                         me[9] == in[team * kTeam + place[group][width - 1 - lane]] && me[10] == before + v && me[11] == any;
                before += v;
            }
        }
        wrong += !right;
    }
    return wrong;
}

WorkResult workLanes(Work *w)
{
    WorkResult r = {0};
    id<MTLBuffer> in = [w.device newBufferWithLength:kTeams * kTeam * 4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> told = [w.device newBufferWithLength:kTeams * kTeam * 48 options:MTLResourceStorageModeShared];
    id<MTLBuffer> sums = [w.device newBufferWithLength:kTeams * 4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> a = [w.device newBufferWithLength:kTeams * 256 options:MTLResourceStorageModeShared];
    id<MTLBuffer> b = [w.device newBufferWithLength:kTeams * 256 options:MTLResourceStorageModeShared];
    id<MTLBuffer> product = [w.device newBufferWithLength:kTeams * 256 options:MTLResourceStorageModeShared];
    if (!in || !told || !sums || !a || !b || !product) return WORK_FAIL(r, false, "no memory");
    uint32_t *numbers = in.contents;
    float *x = a.contents, *y = b.contents;
    for (uint32_t i = 0; i < kTeams * kTeam; ++i) numbers[i] = work_start(i, 3) >> 4;
    for (uint32_t i = 0; i < kTeams * 64; ++i) x[i] = work_start(i, 1) >> 28, y[i] = work_start(i, 2) >> 28;      // small whole numbers: the product is exact
    memset(told.contents, 0xff, told.length), memset(sums.contents, 0xff, sums.length), memset(product.contents, 0xff, product.length);
    NSUInteger width = 0, width32 = 0, widthMatrix = 0;
    const double from = workNow();
    NSString *whyTold = lanes(w, @"lanes_as_told", @[in, told], kTeam, 0, &r.gpu, &width);
    NSString *why32 = lanes(w, @"lanes_of_32", @[in, sums], kTeam, 32, &r.gpu, &width32);
    NSString *whyMatrix = lanes(w, @"lanes_matrix", @[a, b, product], 32, 0, &r.gpu, &widthMatrix);
    r.ms = workNow() - from;
    if (WORK_SPOIL("lanes")) ((float *)product.contents)[77] += 1, ((uint32_t *)sums.contents)[5] ^= 1, ((uint32_t *)told.contents)[12 * 300 + 9] ^= 1;
    const uint32_t wrongTold = whyTold ? kTeams : wrongAsTold(numbers, told.contents);
    uint32_t wrong32 = 0, wrongMatrix = 0;
    const uint32_t *sum = sums.contents;
    const float *got = product.contents;
    for (uint32_t team = 0; team < kTeams; ++team) {
        uint32_t all = 0;
        for (uint32_t i = 0; i < kTeam; ++i) all += numbers[team * kTeam + i];
        wrong32 += sum[team] != all;
        bool right = true;
        for (uint32_t row = 0; row < 8; ++row)
            for (uint32_t column = 0; column < 8; ++column) {
                float is = 0;
                for (uint32_t k = 0; k < 8; ++k) is += x[team * 64 + row * 8 + k] * y[team * 64 + k * 8 + column];
                right &= got[team * 64 + row * 8 + column] == is;
            }
        wrongMatrix += !right;
    }
    r.right = !wrongTold && !wrong32 && !wrongMatrix && !whyTold && !why32 && !whyMatrix;
    r.lost = (whyTold && ![whyTold containsString:@"compile"]) || (why32 && ![why32 containsString:@"compile"]) || (whyMatrix && ![whyMatrix containsString:@"compile"]);
    NSString *why = whyTold ?: why32 ?: whyMatrix;
    snprintf(r.text, sizeof r.text, "%lu lanes; wrong of %u groups: as the lanes say %u, written for 32 lanes %u, matrices %u%s%s", width, kTeams, wrongTold, wrong32, wrongMatrix,
             why ? "; " : "", why ? why.UTF8String : "");
    return r;
}
