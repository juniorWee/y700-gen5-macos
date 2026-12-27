// SPDX-License-Identifier: BSD-2-Clause-Patent
// BALDUR (TB323FU / SM8850P) macOS 27.3 OS services bootstrap:
//   - AppleKeyStoreState (aks=1 aks-sls=3)
//   - SoftwareAES (IOAESAccelerator on Oryon ARMv8.2 Crypto Extensions)
//   - Synthetic en0 Ethernet (for IOTimeSyncFamily / clocksyncd / WindowServer)
//   - NativeSoftGpu (Stage 2 CPU Metal accelerator for WindowServer bring-up)
//   - GopDisplay (macOS 27.3 IOMobileFramebufferLegacy 1904x3040 scanout)
#include <IOKit/IOLib.h>
#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSString.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void baldur_aks_meta_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" void baldur_aes_meta_init(void) __asm__("__GLOBAL__sub_I_NativeAES.cpp");
extern "C" void baldur_soft_gpu_meta_init(void) __asm__("__GLOBAL__sub_I_NativeSoftGpu.cpp") __attribute__((weak_import));
extern "C" IOService *native_keyevents_allocate(void);
extern "C" IOService *native_aes_allocate(void);
extern "C" IOService *native_soft_gpu_allocate(void) __attribute__((weak_import));
extern "C" void baldur_ethernet_probe(void) __attribute__((weak_import));
extern "C" void native_baldur_gop_display_start(void) __attribute__((weak_import));
extern "C" uint32_t baldur_display_state __attribute__((weak_import));      // XNU patch 0126
extern "C" void baldur_quiet_start(void) __attribute__((weak_import));      // package/BaldurGopDisplay/QuietStart.cpp
extern "C" struct vnode *rootvnode;
extern "C" void baldur_touch_start(void) __attribute__((weak_import));
extern "C" void baldur_cpufreq_start(void) __attribute__((weak_import));
extern "C" void baldur_llcc_start(void) __attribute__((weak_import));
extern "C" void baldur_more_pages_start(void) __attribute__((weak_import));
extern "C" void baldur_lab_start(void);
extern "C" void baldur_drivers_start(void);
extern "C" bool baldur_wifi_ethernet_start(void);
extern "C" void iceland_adreno840_probe(void) __attribute__((weak_import));
extern "C" volatile uint32_t native_aes_kat_status;
extern "C" volatile uint32_t native_aes_registered;
extern "C" volatile uint32_t native_aes_interface_status;
extern "C" volatile uint32_t baldur_soft_gpu_prop_reads;
namespace {
uint32_t gServicesStarted = 0;
uint32_t gSoftGpuRegistered = 0;
volatile bool gHardwareGpu = false;
uint32_t gSoftGpuBusy = 0;
uint32_t gSoftGpuAttempts = 0;
OSReturn gSoftGpuLastLoad = kOSReturnSuccess;
uint32_t gSoftGpuLastSize = 0;
const char *gSoftGpuLastStep = "uninit";
const OSMetaClass *gAesParent = nullptr;
const OSMetaClass *gAccelParent = nullptr;

bool startSoftGpuOnce(IOService *resources, unsigned maxAttempts)
{
    unsigned softGpuOn = 1;
    PE_parse_boot_argn("baldur-soft-gpu", &softGpuOn, sizeof(softGpuOn));
    if (!softGpuOn || !baldur_soft_gpu_meta_init || !native_soft_gpu_allocate || !resources) {
        gSoftGpuLastStep = !softGpuOn ? "disabled" : "missing-hooks";
        return false;
    }
    if (__atomic_load_n(&gSoftGpuRegistered, __ATOMIC_ACQUIRE)) {
        return true;
    }
    const OSSymbol *accName = OSSymbol::withCString("IOAccelerator");
    const OSMetaClass *accMeta = accName ? OSMetaClass::getMetaClassWithName(accName) : nullptr;
    OSReturn gfxLoad = kOSReturnSuccess;
    if (maxAttempts == 0) {
        maxAttempts = 1;
    }
    for (unsigned attempt = 0; !accMeta && attempt < maxAttempts; ++attempt) {
        gSoftGpuAttempts++;
        gfxLoad = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
        accMeta = accName ? OSMetaClass::getMetaClassWithName(accName) : nullptr;
        if (!accMeta && attempt + 1 < maxAttempts) {
            IOSleep(500);
        }
    }
    if (accName) {
        accName->release();
    }
    gSoftGpuLastLoad = gfxLoad;
    gSoftGpuLastSize = accMeta ? accMeta->getClassSize() : 0u;
    printf("BALDUR Services: IOAccelerator load=%x meta=%p size=0x%x (tries=%u)\n",
           gfxLoad, accMeta, gSoftGpuLastSize, gSoftGpuAttempts);
    if (!accMeta) {
        gSoftGpuLastStep = "no-ioaccel";
        return false;
    }
    gAccelParent = accMeta;
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        gSoftGpuLastStep = "preModLoad";
        printf("BALDUR Services: NativeSoftGpu preModLoad failed\n");
        return false;
    }
    baldur_soft_gpu_meta_init();
    OSReturn postRc = OSMetaClass::postModLoad(handle);
    if (postRc != kOSReturnSuccess) {
        gSoftGpuLastStep = "postModLoad";
        printf("BALDUR Services: NativeSoftGpu postModLoad failed %x\n", postRc);
        return false;
    }
    IOService *gpu = native_soft_gpu_allocate();
    if (!gpu) {
        gSoftGpuLastStep = "alloc";
        printf("BALDUR Services: NativeSoftGpu alloc failed\n");
        return false;
    }
    if (!gpu->init()) {
        gSoftGpuLastStep = "init";
        printf("BALDUR Services: NativeSoftGpu init failed\n");
        gpu->release();
        return false;
    }
    gpu->setProperty("IOClass", "NativeSoftAccelerator");
    gpu->setProperty("IOProviderClass", "IOResources");
    gpu->setProperty("IOMatchCategory", "NativeSoftAccelerator");
    gpu->setProperty("MetalPluginName", "NativeSoftMetal");
    gpu->setProperty("MetalPluginClassName", "NativeSoftMetalDevice");
    const char *step = !gpu->attach(resources) ? "attach" :
                       !gpu->start(resources) ? "start" : nullptr;
    printf("BALDUR Services: NativeSoftGpu %s\n", step ? step : "started");
    if (step) {
        gSoftGpuLastStep = step;
        gpu->release();
        return false;
    }
    gSoftGpuLastStep = "started";
    __atomic_store_n(&gSoftGpuRegistered, 1u, __ATOMIC_RELEASE);
    return true;
}

/* Two threads may want it at the same moment: the GPU driver when its GPU fails, and the display's. */
bool startSoftGpu(IOService *resources, unsigned maxAttempts)
{
    while (__atomic_exchange_n(&gSoftGpuBusy, 1u, __ATOMIC_ACQ_REL)) {
        IOSleep(20);
    }
    const bool started = startSoftGpuOnce(resources, maxAttempts);
    __atomic_store_n(&gSoftGpuBusy, 0u, __ATOMIC_RELEASE);
    return started;
}

void gopDisplayStartThread(void *)
{
    /* Wait briefly for bsd_init / root mount / IOKit matching before probing IOSurfaceRoot. baldur-fast bit 0: until the root volume is
     * there (1.1 s after the kernel's start instead of 3.9), so that WindowServer, which starts at 4.0 s, need not wait for the display. */
    unsigned fast = 0;
    (void)PE_parse_boot_argn("baldur-fast", &fast, sizeof(fast));
    if (fast & 1) {
        for (unsigned i = 0; i < 150 && !__atomic_load_n(&rootvnode, __ATOMIC_ACQUIRE); ++i) {
            IOSleep(20);
        }
    } else {
        IOSleep(3000);
    }
    OSDictionary *matching = IOService::serviceMatching("IOResources");
    IOService *resources = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    if (matching) {
        matching->release();
    }
    if (resources && !gHardwareGpu && !__atomic_load_n(&gSoftGpuRegistered, __ATOMIC_ACQUIRE)) {
        (void)startSoftGpu(resources, 6);
    }
    if (native_baldur_gop_display_start) {
        native_baldur_gop_display_start();
        if (&baldur_display_state) __atomic_store_n(&baldur_display_state, 2u, __ATOMIC_RELEASE);      // registered, or it never will be
    }
    /* Retry SoftGpu after GopDisplay (which waits for IOSurfaceRoot and loads
     * IOGraphicsFamily via IODisplayConnect) so IOAccelerator is guaranteed live. */
    if (resources && !gHardwareGpu && !__atomic_load_n(&gSoftGpuRegistered, __ATOMIC_ACQUIRE)) {
        (void)startSoftGpu(resources, 40);
    }
    if (resources) {
        resources->release();
    }
    IOExitThread();
}
}

extern "C" const OSMetaClass *native_baldur_aes_parent(void)
{
    if (!gAesParent) {
        panic("BALDUR Services: IOAESAccelerator parent not resolved before NativeAES metaclass init");
    }
    return gAesParent;
}

extern "C" const OSMetaClass *native_baldur_accel_parent(void)
{
    if (!gAccelParent) {
        panic("BALDUR Services: IOAccelerator parent not resolved before NativeSoftGpu metaclass init");
    }
    return gAccelParent;
}

/* The display driver waits for the GPU only while this is 1: a job stuck in the self test must not hold back frames the CPU drew. */
extern "C" __attribute__((visibility("hidden"))) volatile uint32_t baldur_gpu_draws;
volatile uint32_t baldur_gpu_draws = 0;

extern "C" void baldur_gpu_result(bool metal, bool working)
{
    __atomic_store_n(&baldur_gpu_draws, metal ? 1u : 0u, __ATOMIC_RELEASE);
    printf("BALDUR Gpu: Adreno 840 %s, %s\n", working ? "works" : "FAILED", metal ? "given to Metal" : "the CPU draws");
    if (metal || !gHardwareGpu) {
        return;
    }
    gHardwareGpu = false;
    OSDictionary *matching = IOService::serviceMatching("IOResources");
    IOService *resources = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    OSSafeReleaseNULL(matching);
    if (resources) {
        (void)startSoftGpu(resources, 40);
        resources->release();
    }
}

extern "C" void native_baldur_services_start(void)
{
    if (__atomic_exchange_n(&gServicesStarted, 1u, __ATOMIC_ACQ_REL)) {
        return;
    }
    if (baldur_quiet_start) {
        baldur_quiet_start();
    }

    /* 1. Load IOCryptoAcceleratorFamily so IOAESAccelerator metaclass is live. */
    OSReturn aesLoad = OSKextLoadKextWithIdentifier("com.apple.iokit.IOCryptoAcceleratorFamily");
    const OSSymbol *aesName = OSSymbol::withCString("IOAESAccelerator");
    const OSMetaClass *aesMeta = aesName ? OSMetaClass::getMetaClassWithName(aesName) : nullptr;
    if (aesName) {
        aesName->release();
    }
    uint32_t aesSize = aesMeta ? aesMeta->getClassSize() : 0u;
    printf("BALDUR Services: IOAESAccelerator load=%x meta=%p size=0x%x\n",
           aesLoad, aesMeta, aesSize);
    bool aesParentOk = (aesMeta != nullptr && aesSize == 0x120u);
    if (aesParentOk) {
        gAesParent = aesMeta;
    }

    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        printf("BALDUR Services: preModLoad failed\n");
        return;
    }
    baldur_aks_meta_init();
    if (aesParentOk) {
        baldur_aes_meta_init();
    }
    OSReturn status = OSMetaClass::postModLoad(handle);
    if (status != kOSReturnSuccess) {
        printf("BALDUR Services: postModLoad failed %x\n", status);
        return;
    }

    OSDictionary *matching = IOService::serviceMatching("IOResources");
    IOService *resources = matching ? IOService::waitForMatchingService(matching, 5000000000ULL) : nullptr;
    if (matching) {
        matching->release();
    }
    if (!resources) {
        printf("BALDUR Services: IOResources unavailable\n");
        return;
    }

    if (IOService *aks = native_keyevents_allocate()) {
        const char *step = !aks->init() ? "init" : !aks->attach(resources) ? "attach" :
                           !aks->start(resources) ? "start" : nullptr;
        printf("BALDUR Services: AppleKeyStore %s\n", step ? step : "started");
    }

    if (aesParentOk) {
        if (IOService *aes = native_aes_allocate()) {
            const char *step = !aes->init() ? "init" : !aes->attach(resources) ? "attach" :
                               !aes->start(resources) ? "start" : nullptr;
            printf("BALDUR Services: SoftwareAES %s kat=%u reg=%u iface=%u\n",
                   step ? step : "started",
                   native_aes_kat_status, native_aes_registered, native_aes_interface_status);
        }
    }

    /* The system cache's slices (baldur-llcc): before the GPU, which asks for its slice, and long before the audio DSP. */
    if (baldur_llcc_start) {
        baldur_llcc_start();
    }

    /* baldur-gpu=2: the Adreno driver publishes the accelerator, or calls baldur_gpu_result to get the software one. */
    unsigned gpu = 0;
    (void)PE_parse_boot_argn("baldur-gpu", &gpu, sizeof(gpu));
    if (gpu && iceland_adreno840_probe) {
        gHardwareGpu = gpu == 2;
        iceland_adreno840_probe();
    }
    if (!gHardwareGpu) {
        (void)startSoftGpu(resources, 1);
    }

    if (!baldur_wifi_ethernet_start() && baldur_ethernet_probe) {
        baldur_ethernet_probe();
    }

    if (native_baldur_gop_display_start) {
        if (&baldur_display_state) __atomic_store_n(&baldur_display_state, 1u, __ATOMIC_RELEASE);      // WindowServer's start waits from now on
        IOThread thr = IOCreateThread(gopDisplayStartThread, nullptr);
        if (!thr && &baldur_display_state) __atomic_store_n(&baldur_display_state, 2u, __ATOMIC_RELEASE);
        printf("BALDUR Services: GopDisplay async thread=%p\n", (void *)thr);
    }

    baldur_lab_start();
    if (baldur_more_pages_start) {
        baldur_more_pages_start();      /* baldur-more-memory; its last reading comes shortly before the lab's reports */
    }
    if (baldur_cpufreq_start) {
        baldur_cpufreq_start();
    }
    if (baldur_touch_start) {
        baldur_touch_start();
    }
    baldur_drivers_start();
}
