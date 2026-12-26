// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-workbench: what its files share. The tests are in WorkGpu.m, WorkPicture.m and WorkFilm.m, the table and the watching process in
// baldur-workbench.m, the arithmetic of the checks in WorkMath.h.
#pragma once
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <time.h>
#include "WorkMath.h"

typedef struct {
    double ms;          // how long the work took, without making its input and without the check
    double gpu;         // of that, what the GPU says it took; 0: not known
    double rate;        // the long kernels: million steps a second, which follows the GPU's clock
    bool right;         // as the processors have it
    bool lost;          // the GPU reported an error or never answered: whoever works on with this process may only see what follows from that
    char text[320];     // what was compared and how far off it was
} WorkResult;

@interface Work : NSObject
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, strong) id<MTLCommandQueue> queue;
@property (nonatomic, strong) id<MTLLibrary> library;                       // the kernels of WorkGpu.m
@property (nonatomic) bool quick;
@property (nonatomic, strong) NSMutableDictionary<NSString *, id> *kept;     // inputs and the processors' results: made once, then used in every round
@end

static inline double workNow(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }      // ms

// Hands the command buffer in and waits. NULL: the GPU says it is done; otherwise what went wrong. gpu (ms) is added to.
NSString *workFinish(id<MTLCommandBuffer> buffer, double seconds, double *gpu);
id<MTLComputePipelineState> workPipeline(Work *w, NSString *name, NSString **why);

WorkResult workCoreImage(Work *w);
WorkResult workConvolution(Work *w);
WorkResult workLanes(Work *w);
WorkResult workFaces(Work *w);
WorkResult workFilm(Work *w);
WorkResult workSlices(Work *w);
WorkResult workThree(Work *w);
WorkResult workEight(Work *w);

// A tool built with -DWORK_SPOILER falsifies one result where BALDUR_WORK_SPOIL names the test: does the check see it? Never in the tablet's.
#ifdef WORK_SPOILER
#define WORK_SPOIL(name) (getenv("BALDUR_WORK_SPOIL") && !strcmp(getenv("BALDUR_WORK_SPOIL"), name))
#else
#define WORK_SPOIL(name) false
#endif

#define WORK_FAIL(r, isLost, ...) ({ (r).right = false; (r).lost = (isLost); snprintf((r).text, sizeof (r).text, __VA_ARGS__); (r); })
