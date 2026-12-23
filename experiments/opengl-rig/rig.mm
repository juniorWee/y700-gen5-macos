// Test rig, never installed: puts our Metal device (host-mock transport, A840 profile) into a process of this Mac, so that Apple's own
// OpenGL renderer drives it. The mock swallows submits: calls and shader compiles are real, pixels are not.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>
extern "C" id<MTLDevice> nm_v2_create_host_test_device(void);
extern "C" void nm_v2_host_test_set_registry_id(id<MTLDevice> device, uint64_t registryID);
static id<MTLDevice> gOurs;
// The first process of a run says that the rig is there (rig.sh looks for it); children inherit the variable and keep quiet.
__attribute__((constructor)) static void rigHello(void) {
    if (getenv("RIG_HELLO")) return;
    setenv("RIG_HELLO", "1", 1);
    fprintf(stderr, "rig: in place\n");
}
static NSArray<id<MTLDevice>> *rigCopyAllDevices(void) NS_RETURNS_RETAINED {
    NSArray<id<MTLDevice>> *real = MTLCopyAllDevices();
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        gOurs = nm_v2_create_host_test_device();
        // The renderer looks its device up by the accelerator's registry id.
        if (gOurs && real.count) nm_v2_host_test_set_registry_id(gOurs, real[0].registryID);
        fprintf(stderr, "rig: our device %s\n", gOurs ? gOurs.name.UTF8String : "MISSING");
    });
    return gOurs ? @[ gOurs ] : real;
}
__attribute__((used, section("__DATA,__interpose"))) static struct { const void *with, *what; } kInterpose[] = {
    {(const void *)&rigCopyAllDevices, (const void *)&MTLCopyAllDevices}};

// Every batch goes through the real A8XX emitter (configuration as in the live path, without LRZ, binning and border table) and is kept as
// a .rd file (RIG_RD names the start of the path), so that the packets can be read afterwards.
#include "pm4_a8xx/pm4_a8xx_cabi.h"
#include <stdlib.h>
extern "C" int32_t rig_batch(const uint8_t *bytes, size_t length, uint64_t generation, uint32_t chip, uint32_t dwords, uint32_t refs, uint32_t relocs, uint32_t segments,
                              const NmPm4OqConfig *queries) {
    static int number;
    NmPm4EmitConfig config = {};
    config.max_dwords_per_ib = dwords, config.max_bo_refs_per_ib = refs, config.max_relocs_per_ib = relocs, config.max_segments = segments;
    config.chip_id = chip;
    NmPm4SegmentedResult result = {};
    const NmEmitStatus status = queries ? nm_pm4_a8xx_emit_batch_inprocess_with_oq(bytes, length, generation, &config, queries, &result)
                                        : nm_pm4_a8xx_emit_batch_inprocess(bytes, length, generation, &config, &result);
    if (status != NM_EMIT_OK) {
        fprintf(stderr, "rig: EMIT FAILED %d %s\n", (int)status, nm_pm4_a8xx_last_error_detail());
        return (int32_t)status;
    }
    ++number;
    if (const char *start = getenv("RIG_RD")) {
        char path[1024];
        snprintf(path, sizeof path, "%s-%d.rd", start, number);
        nm_pm4_a8xx_write_rd(&result, 0x1000000, path);
    }
    nm_pm4_a8xx_result_free(&result);
    return 0;
}
