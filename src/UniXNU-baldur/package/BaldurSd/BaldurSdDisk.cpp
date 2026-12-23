// SPDX-License-Identifier: BSD-2-Clause-Patent
// The card slot as macOS sees it: a removable, ejectable drive of the storage family, there from the start and usually empty. The class is
// registered when the driver starts, below the IOBlockStorageDevice that package/SourceStorage.cpp has registered for the internal disks.
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <libkern/OSKextLib.h>
#include <mach/kmod.h>

#include "BaldurSdDisk.h"

extern kmod_info_t g_kernel_kmod_info;
extern "C" void baldur_sd_construct(void) __asm__("__GLOBAL__sub_I_BaldurSdDisk.cpp");

class BaldurSdDisk : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(BaldurSdDisk)
    char name_[24] = {};

public:
    bool start(IOService *provider) override;
    IOReturn doEjectMedia() override {return baldur_sd_eject();}
    IOReturn doFormatMedia(UInt64) override {return kIOReturnUnsupported;}
    UInt32 doGetFormatCapacities(UInt64 *, UInt32) const override {return 0;}
    char *getVendorString() override {return const_cast<char *>("SD Card");}
    char *getProductString() override;
    char *getRevisionString() override {return const_cast<char *>("1.0");}
    char *getAdditionalDeviceInfoString() override {return const_cast<char *>("microSD slot");}
    IOReturn reportBlockSize(UInt64 *size) override
    {
        *size = 512;
        return kIOReturnSuccess;
    }
    IOReturn reportEjectability(bool *can) override
    {
        *can = true;
        return kIOReturnSuccess;
    }
    IOReturn reportRemovability(bool *is) override
    {
        *is = true;
        return kIOReturnSuccess;
    }
    IOReturn reportMaxValidBlock(UInt64 *last) override
    {
        uint64_t sectors = 0;
        bool readOnly = true;
        if (!baldur_sd_medium(&sectors, &readOnly, nullptr) || !sectors) return kIOReturnNoMedia;
        *last = sectors - 1;
        return kIOReturnSuccess;
    }
    IOReturn reportWriteProtection(bool *is) override
    {
        uint64_t sectors = 0;
        if (!baldur_sd_medium(&sectors, is, nullptr)) return kIOReturnNoMedia;
        return kIOReturnSuccess;
    }
    IOReturn reportMediaState(bool *present, bool *changed) override
    {
        uint64_t sectors = 0;
        bool readOnly = true;
        *present = baldur_sd_medium(&sectors, &readOnly, nullptr);
        if (changed) *changed = false;                  // changes are told, not asked for
        return kIOReturnSuccess;
    }
    IOReturn doSynchronizeCache() override {return baldur_sd_flush();}
    IOReturn doSynchronize(UInt64, UInt64, IOStorageSynchronizeOptions) override {return baldur_sd_flush();}
    IOReturn getWriteCacheState(bool *on) override      // the card's own is never switched on
    {
        *on = false;
        return kIOReturnSuccess;
    }
    IOReturn setWriteCacheState(bool) override {return kIOReturnUnsupported;}
    IOReturn doAsyncReadWrite(IOMemoryDescriptor *, UInt64, UInt64, IOStorageAttributes *, IOStorageCompletion *) override;
};
OSDefineMetaClassAndStructors(BaldurSdDisk, IOBlockStorageDevice)

static BaldurSdDisk *gDisk;

bool BaldurSdDisk::start(IOService *provider)
{
    if (!IOBlockStorageDevice::start(provider)) return false;
    const struct {const char *table, *key, *value;} words[] = {
        {kIOPropertyProtocolCharacteristicsKey, kIOPropertyPhysicalInterconnectTypeKey, kIOPropertyPhysicalInterconnectTypeSecureDigital},
        {kIOPropertyProtocolCharacteristicsKey, kIOPropertyPhysicalInterconnectLocationKey, kIOPropertyInternalKey},    // as in a MacBook
        {kIOPropertyDeviceCharacteristicsKey, kIOPropertyMediumTypeKey, kIOPropertyMediumTypeSolidStateKey},
    };
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i) {
        OSDictionary *found = OSDynamicCast(OSDictionary, getProperty(words[i].table));
        OSDictionary *table = found ? OSDictionary::withDictionary(found) : OSDictionary::withCapacity(2);
        OSString *value = OSString::withCString(words[i].value);
        const bool set = table && value && table->setObject(words[i].key, value) && setProperty(words[i].table, table);
        OSSafeReleaseNULL(value);
        OSSafeReleaseNULL(table);
        if (!set) return false;
    }
    const struct {const char *key; uint64_t value;} limits[] = {
        {kIOMaximumBlockCountReadKey, kSdPoolBytes / 512}, {kIOMaximumBlockCountWriteKey, kSdPoolBytes / 512},
        {kIOMaximumByteCountReadKey, kSdPoolBytes}, {kIOMaximumByteCountWriteKey, kSdPoolBytes},
        {kIOMaximumSegmentCountReadKey, kSdPoolBytes / 4096}, {kIOMaximumSegmentCountWriteKey, kSdPoolBytes / 4096},
    };
    for (const auto &limit : limits) setProperty(limit.key, limit.value, 64);
    registerService();
    return true;
}

char *BaldurSdDisk::getProductString()
{
    uint64_t sectors = 0;
    bool readOnly = true;
    char name[8] = {};
    name_[0] = 0;
    if (baldur_sd_medium(&sectors, &readOnly, name)) strlcpy(name_, name, sizeof name_);
    return name_;
}

IOReturn BaldurSdDisk::doAsyncReadWrite(IOMemoryDescriptor *buffer, UInt64 block, UInt64 count, IOStorageAttributes *,
                                        IOStorageCompletion *completion)
{
    uint64_t sectors = 0;
    bool readOnly = true;
    if (!buffer || !completion || !completion->action || !count) return kIOReturnBadArgument;
    const IODirection direction = buffer->getDirection();
    if (direction != kIODirectionIn && direction != kIODirectionOut) return kIOReturnBadArgument;
    if (!baldur_sd_medium(&sectors, &readOnly, nullptr)) return kIOReturnNoMedia;
    if (block >= sectors || count > sectors - block || buffer->getLength() < count * 512) return kIOReturnBadArgument;
    if (direction == kIODirectionOut && readOnly) return kIOReturnNotWritable;
    return baldur_sd_submit(direction == kIODirectionOut, block, count, buffer, completion);
}

bool baldur_sd_disk_publish(void)
{
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return false;
    baldur_sd_construct();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return false;
    OSDictionary *matching = IOService::serviceMatching("IOPlatformExpertDevice");
    IOService *provider = matching ? IOService::waitForMatchingService(matching, 5000000000ull) : nullptr;
    OSSafeReleaseNULL(matching);
    if (!provider) return false;
    BaldurSdDisk *disk = new BaldurSdDisk;
    bool attached = false;
    const bool up = disk && disk->init(static_cast<OSDictionary *>(nullptr)) && (attached = disk->attach(provider)) && disk->start(provider);
    provider->release();
    if (!up) {
        if (attached) disk->detach(provider);
        OSSafeReleaseNULL(disk);
        return false;
    }
    // The family's driver must have asked its first questions before it is told of a card, or it takes the card for a fixed disk.
    (void)disk->waitQuiet(10000000000ull);
    gDisk = disk;                                       // for the life of the system
    return true;
}

void baldur_sd_disk_tell(bool present)
{
    const uintptr_t state = present ? kIOMediaStateOnline : kIOMediaStateOffline;
    (void)gDisk->messageClients(kIOMessageMediaStateHasChanged, reinterpret_cast<void *>(state));
}
