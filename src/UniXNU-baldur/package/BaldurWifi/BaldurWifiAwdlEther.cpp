// SPDX-License-Identifier: BSD-2-Clause-Patent
// awdl0, the interface AirDrop talks over: a second IOEthernetController beside en0 (BaldurWifiEther.cpp says how macOS takes such a class
// for a Wi-Fi interface). From UniXNU-sheng package/ShengEthernet.cpp, its awdl0 half. It exists only with the boot argument baldur-awdl=1;
// without it not even these classes are registered (their constructor is kept out of __mod_init_func by the build and called here).
//
// wifip2pd finds it by IO80211VirtualInterfaceRole "AirLink", asks it over the same request channel as en0, and gets its events through
// memory it shares with this driver (the event pipe) instead of the kernel event socket. What the requests do is in BaldurWifiAwdl.cpp.
#include "BaldurWifiInternal.h"
#include "BaldurWifiChannel.h"
#include "WifiAwdlIoucRing.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <net/kpi_interface.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/kpi_mbuf.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-anon-enum-enum-conversion"   // the family's headers mix anonymous enums
#define __PRIVATE_SPI__                                         // the family in the kernelcache uses the controller's slots 2 to 5
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IONetworkMedium.h>
#pragma clang diagnostic pop

static_assert(sizeof(IOEthernetController) == BALDUR_WIFI_CONTROLLER_SIZE, "IOEthernetController as in the kernelcache");
static_assert(sizeof(IOEthernetInterface) == BALDUR_WIFI_INTERFACE_SIZE, "IOEthernetInterface as in the kernelcache");
static_assert(sizeof(sheng_awdl_iouc_event_meta) == 0x30 && sizeof(sheng_awdl_iouc_ring_state) == 8, "the framework's event pipe");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void baldur_wifi_awdl_classes(void) __asm__("__GLOBAL__sub_I_BaldurWifiAwdlEther.cpp");

// Extended interface flags (bsd/net/if_private.h). mDNSResponder and wifip2pd know an AWDL interface by them; the kernel takes the first
// four together only (ifnet_awdl_check_eflags). LOCALNET_PRIVATE, IPV6_ND6ALT, RESTRICTED_RECV, AWDL, NOACKPRI: what a Mac's awdl0 has.
static constexpr uint32_t kAwdlFlags = 0x00020000u | 0x00040000u | 0x00080000u | 0x00100000u | 0x00200000u;

static constexpr uint32_t kEventActionFrame = 48;               // a frame of a device nearby: for privileged clients only

static volatile bool gLink;

class BaldurAwdlUserClient;
static IOLock *gPipeLock;                                       // the clients with an event pipe and everything in a pipe; made before awdl0
static BaldurAwdlUserClient *gPipes;

class BaldurAwdlUserClient : public IOUserClient {
    OSDeclareDefaultStructors(BaldurAwdlUserClient)
    bool administrator = false;
    // Under gPipeLock:
    IOBufferMemoryDescriptor *ring = nullptr, *offsets = nullptr;
    OSAsyncReference64 wake = {};
    bool canWake = false, listed = false;
    uint16_t sequence = 0;
    BaldurAwdlUserClient *next = nullptr;

public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override
    {
        if (!IOUserClient::initWithTask(owningTask, securityID, type)) return false;
        administrator = clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        return true;
    }
    IOReturn clientClose() override
    {
        closePipe();
        terminate();
        return kIOReturnSuccess;
    }
    void free() override
    {
        closePipe();                                            // from here on the event side cannot find this object any more
        OSSafeReleaseNULL(ring);
        OSSafeReleaseNULL(offsets);
        IOUserClient::free();
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        switch (selector) {
        case 0: return baldur_wifi_channel::request(args, administrator, baldur_wifi_awdl_request);
        case 1:                                                 // requests go through this connection: yes
        case 5: return baldur_wifi_channel::answerByte(args, 1);   // and so do events
        case 2: return setWake(args);
        case 3: return openPipe();
        case 4: closePipe(); return kIOReturnSuccess;
        case 7: return baldur_wifi_channel::answerByte(args, 0);   // a DriverKit driver: no
        default: return kIOReturnUnsupported;
        }
    }
    // The pipe's memory: 1 the ring (read only for the client), 2 its two offsets.
    IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override
    {
        if (!options || !memory) return kIOReturnBadArgument;
        IOReturn result = kIOReturnNotReady;
        IOLockLock(gPipeLock);
        if (IOBufferMemoryDescriptor *wanted = type == 1 ? ring : type == 2 ? offsets : nullptr) {
            wanted->retain();
            *options = type == 1 ? static_cast<IOOptionBits>(kIOMapReadOnly) : 0;
            *memory = wanted;
            result = kIOReturnSuccess;
        }
        IOLockUnlock(gPipeLock);
        return result;
    }

    static void sendToAll(uint32_t code, const void *payload, size_t length)
    {
        if (!gPipeLock) return;
        clock_sec_t seconds = 0;
        clock_usec_t microseconds = 0;
        clock_get_calendar_microtime(&seconds, &microseconds);
        IOLockLock(gPipeLock);
        for (BaldurAwdlUserClient *client = gPipes; client; client = client->next) client->send(code, payload, length, seconds, microseconds);
        IOLockUnlock(gPipeLock);
    }

private:
    static IOBufferMemoryDescriptor *shared(uint32_t bytes)
    {
        return IOBufferMemoryDescriptor::inTaskWithOptions(
            kernel_task, static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared), bytes, page_size);
    }
    IOReturn openPipe()
    {
        IOBufferMemoryDescriptor *newRing = shared(SHENG_AWDL_IOUC_RING_BYTES), *newOffsets = shared(SHENG_AWDL_IOUC_STATE_BYTES);
        const bool made = newRing && newOffsets;
        IOLockLock(gPipeLock);
        if (!ring && !offsets && made) {
            ring = newRing;
            offsets = newOffsets;
            newRing = newOffsets = nullptr;
        }
        const bool ready = ring && offsets;
        if (ready) {                                            // a second start begins with an empty ring in the same memory
            memset(ring->getBytesNoCopy(), 0, SHENG_AWDL_IOUC_RING_BYTES);
            memset(offsets->getBytesNoCopy(), 0, SHENG_AWDL_IOUC_STATE_BYTES);
            sequence = 0;
            enlist();
        }
        IOLockUnlock(gPipeLock);
        OSSafeReleaseNULL(newRing);
        OSSafeReleaseNULL(newOffsets);
        return ready ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    IOReturn setWake(IOExternalMethodArguments *args)
    {
        if (!args->asyncReference || args->asyncWakePort == MACH_PORT_NULL) return kIOReturnBadArgument;
        OSAsyncReference64 old = {};
        const uint32_t count = args->asyncReferenceCount < kOSAsyncRef64Count ? args->asyncReferenceCount : static_cast<uint32_t>(kOSAsyncRef64Count);
        IOLockLock(gPipeLock);
        const bool had = canWake;
        memcpy(old, wake, sizeof old);
        memset(wake, 0, sizeof wake);
        memcpy(wake, args->asyncReference, count * sizeof wake[0]);
        canWake = true;
        if (ring && offsets) enlist();
        IOLockUnlock(gPipeLock);
        if (had) releaseAsyncReference64(old);
        return kIOReturnSuccess;
    }
    void closePipe()
    {
        OSAsyncReference64 old = {};
        if (!gPipeLock) return;
        IOLockLock(gPipeLock);
        for (BaldurAwdlUserClient **at = &gPipes; listed && *at; at = &(*at)->next) {
            if (*at != this) continue;
            *at = next;
            next = nullptr;
            listed = false;
            break;
        }
        const bool had = canWake;
        memcpy(old, wake, sizeof old);
        memset(wake, 0, sizeof wake);
        canWake = false;
        IOLockUnlock(gPipeLock);
        if (had) releaseAsyncReference64(old);
    }
    void enlist()
    {
        if (listed) return;
        next = gPipes;
        gPipes = this;
        listed = true;
    }
    void send(uint32_t code, const void *payload, size_t length, uint64_t seconds, uint64_t microseconds)
    {
        if (!ring || !offsets || (code == kEventActionFrame && !administrator)) return;
        auto *state = static_cast<volatile sheng_awdl_iouc_ring_state *>(offsets->getBytesNoCopy());
        // A full ring drops the event: the client is not reading.
        if (!sheng_awdl_iouc_ring_write(static_cast<uint8_t *>(ring->getBytesNoCopy()), SHENG_AWDL_IOUC_RING_BYTES, state, &sequence, code,
                                        "awdl0", payload, length, seconds, microseconds)) return;
        if (canWake) (void)sendAsyncResult64WithOptions(wake, kIOReturnSuccess, nullptr, 0, kIOUserNotifyOptionCanDrop);
    }
};
OSDefineMetaClassAndStructors(BaldurAwdlUserClient, IOUserClient)

class BaldurAwdlInterface : public IOEthernetInterface {
    OSDeclareDefaultStructors(BaldurAwdlInterface)
public:
    const char *getNamePrefix() const override { return "awdl"; }
    SInt32 performCommand(IONetworkController *controller, unsigned long command, void *first, void *second) override
    {
        if (command != baldur_wifi_channel::kSetRequest && command != baldur_wifi_channel::kGetRequest)
            return IOEthernetInterface::performCommand(controller, command, first, second);
        return second ? baldur_wifi_awdl_ioctl(command, second) : ENXIO;
    }
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override
    {
        if (type != 0) return IOEthernetInterface::newUserClient(owningTask, securityID, type, handler);
        BaldurAwdlUserClient *client = OSTypeAlloc(BaldurAwdlUserClient);
        if (!client || !client->initWithTask(owningTask, securityID, type)) {
            OSSafeReleaseNULL(client);
            return kIOReturnNoMemory;
        }
        if (!client->attach(this)) {
            client->release();
            return kIOReturnError;
        }
        if (!client->start(this)) {
            client->detach(this);
            client->release();
            return kIOReturnError;
        }
        baldur_wifi_awdl_opened();
        *handler = client;
        return kIOReturnSuccess;
    }
    IOReturn attachToDataLinkLayer(IOOptionBits options, void *parameter) override
    {
        setInterfaceSubType(IFNET_SUBFAMILY_WIFI);
        const IOReturn result = IOEthernetInterface::attachToDataLinkLayer(options, parameter);
        errno_t flags = ENXIO;
        if (result == kIOReturnSuccess) {
            if (const ifnet_t awdl0 = getIfnet()) flags = ifnet_set_eflags(awdl0, kAwdlFlags, kAwdlFlags);
            char name[16];
            snprintf(name, sizeof name, "%s%u", getNamePrefix(), getUnitNumber());
            setProperty("IOInterfaceName", name);
        }
        WLOG("awdl%u is attached to the network stack: %x, AWDL flags %d", getUnitNumber(), result, flags);
        return result;
    }
};
OSDefineMetaClassAndStructors(BaldurAwdlInterface, IOEthernetInterface)

class BaldurAwdlController : public IOEthernetController {
    OSDeclareDefaultStructors(BaldurAwdlController)
    IOEthernetInterface *interface = nullptr;
    const IONetworkMedium *medium = nullptr;
    uint8_t address[6] = {};
    bool enabled = false;

public:
    static constexpr uint64_t kGigabit = 1000ull * 1000 * 1000;

    void setAddress(const uint8_t mac[6]) { memcpy(address, mac, sizeof address); }
    bool start(IOService *provider) override
    {
        if (!IOEthernetController::start(provider)) return false;
        OSDictionary *media = OSDictionary::withCapacity(1);
        IONetworkMedium *automatic = IONetworkMedium::medium(IOMediumType(kIOMediumIEEE80211Auto), kGigabit);
        const bool made = media && automatic && IONetworkMedium::addMedium(media, automatic) && publishMediumDictionary(media);
        medium = made ? IONetworkMedium::getMediumWithType(getMediumDictionary(), automatic->getType()) : nullptr;
        OSSafeReleaseNULL(automatic);
        OSSafeReleaseNULL(media);
        if (!medium || !setSelectedMedium(medium)) return false;
        setProperty("IOBuiltin", true);
        setProperty("IOClassNameOverride", "IO80211Controller");
        if (!attachInterface(reinterpret_cast<IONetworkInterface **>(&interface), false)) return false;
        interface->setProperty("IOClassNameOverride", "IO80211P2PInterface");
        interface->setProperty("IO80211VirtualInterfaceRole", "AirLink");
        interface->setProperty("NativeSandboxGrantProcess", "airportd,sharingd,wifivelocityd,wifip2pd,rapportd");
        interface->registerService();
        return true;
    }
    void stop(IOService *provider) override
    {
        if (interface) {
            detachInterface(interface);
            OSSafeReleaseNULL(interface);
        }
        IOEthernetController::stop(provider);
    }
    UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }   // as en0
    IONetworkInterface *createInterface() override
    {
        BaldurAwdlInterface *made = OSTypeAlloc(BaldurAwdlInterface);
        if (made && !made->init(this)) OSSafeReleaseNULL(made);
        return made;
    }
    IOReturn getHardwareAddress(IOEthernetAddress *out) override
    {
        if (!out) return kIOReturnBadArgument;
        memcpy(out->bytes, address, sizeof address);
        return kIOReturnSuccess;
    }
    // macOS switches awdl0 on for AirDrop and off when nobody wants it.
    IOReturn enable(IONetworkInterface *) override
    {
        enabled = true;
        baldur_wifi_awdl_enabled(true);
        showLink(gLink);
        return kIOReturnSuccess;
    }
    IOReturn disable(IONetworkInterface *) override
    {
        enabled = false;
        baldur_wifi_awdl_enabled(false);
        showLink(false);
        return kIOReturnSuccess;
    }
    UInt32 outputPacket(mbuf_t packet, void *) override { return static_cast<UInt32>(baldur_wifi_awdl_output(packet)); }   // an errno, as en0
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }

    void linkChanged()
    {
        if (enabled) showLink(gLink);
    }
    ifnet_t bsdInterface() const { return interface ? interface->getIfnet() : nullptr; }

private:
    void showLink(bool up)
    {
        if (up) setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, kGigabit);
        else setLinkStatus(kIONetworkLinkValid, nullptr);
    }
};
OSDefineMetaClassAndStructors(BaldurAwdlController, IOEthernetController)

static BaldurAwdlController *volatile gController;              // started and registered; it stays for good

// After en0: its publisher has loaded IONetworkingFamily. Null when awdl0 exists, otherwise the step that failed.
extern "C" const char *baldur_wifi_awdl_publish(const uint8_t mac[6])
{
    if (!(gPipeLock = IOLockAlloc())) return "lock";
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return "class registration";
    baldur_wifi_awdl_classes();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return "class registration";
    IOService *parent = IOService::getResourceService();
    BaldurAwdlController *controller = OSTypeAlloc(BaldurAwdlController);
    const char *failed = nullptr;
    if (!parent || !controller || !controller->init(nullptr)) {
        failed = "init";
    } else if (controller->setAddress(mac); !controller->attach(parent)) {
        failed = "attach";
    } else if (!controller->start(parent)) {
        controller->detach(parent);
        failed = "start";
    }
    if (failed) {
        OSSafeReleaseNULL(controller);
        return failed;
    }
    controller->registerService();
    gController = controller;
    return nullptr;
}

extern "C" void baldur_wifi_awdl_link(bool up)
{
    gLink = up;
    if (BaldurAwdlController *controller = gController) controller->linkChanged();
}

// Null until the network configuration has named the interface.
extern "C" ifnet_t baldur_wifi_awdl_ifnet(void)
{
    BaldurAwdlController *controller = gController;
    return controller ? controller->bsdInterface() : nullptr;
}

// To every client that has an event pipe. May block; not under a lock of the core.
extern "C" void baldur_wifi_awdl_event(uint32_t code, const void *payload, size_t length)
{
    BaldurAwdlUserClient::sendToAll(code, payload, length);
}
