// SPDX-License-Identifier: BSD-2-Clause-Patent
// en0 of the Wi-Fi driver: an IOEthernetController of the kernelcache's own IONetworkingFamily (Apple's headers; the build compares every
// vtable slot with the kernelcache, scripts/net-ether-26C5035r.json). From UniXNU-sheng package/ShengEthernet.cpp without its AWDL part.
//
// How macOS takes it for a Wi-Fi interface: the controller carries IOClassNameOverride = "IO80211Controller" (SystemConfiguration asks
// IOObjectConformsTo), the interface's subfamily is Wi-Fi, and IO80211.framework finds the interface by IOInterfaceName. The framework
// talks to it over a user client (IOServiceOpen type 0) and, where that is refused, with two ioctls; both end in BaldurWifiNet.cpp.
//
// It exists from the early boot on, before the radio: IOTimeSyncFamily makes its clock from the address of an IOEthernetInterface, and
// WindowServer waits for that clock (BaldurEthernet.cpp says more). That is also why the plain en0 of BaldurEthernet.cpp takes over when
// anything here fails.
//
// The classes register late: their constructor is kept out of __mod_init_func by the build and called here, once the family is there.
#include "BaldurWifiInternal.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <net/kpi_interface.h>
#include <pexpert/pexpert.h>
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

// Our classes start behind the family's: their sizes here must be the kernelcache's.
static_assert(sizeof(IOEthernetController) == BALDUR_WIFI_CONTROLLER_SIZE, "IOEthernetController as in the kernelcache");
static_assert(sizeof(IOEthernetInterface) == BALDUR_WIFI_INTERFACE_SIZE, "IOEthernetInterface as in the kernelcache");

extern kmod_info_t g_kernel_kmod_info;
extern "C" void baldur_wifi_ether_classes(void) __asm__("__GLOBAL__sub_I_BaldurWifiEther.cpp");
extern "C" void baldur_ethernet_probe(void) __attribute__((weak_import));   // the plain en0 (BaldurMacos27Services/BaldurEthernet.cpp)

static int (*volatile gOutput)(mbuf_t);
static int (*volatile gRequest)(unsigned long, void *);
static int (*volatile gKernelRequest)(unsigned long, void *, void *, uint32_t);
static volatile bool gLink;

static constexpr unsigned long kSetRequest = 0x802869c8ul, kGetRequest = 0xc02869c9ul;   // SIOCSA80211, SIOCGA80211

// The framework's request channel. Methods, as IO80211.framework 26C5035r calls them:
//   0  an Apple80211 request: in {request code, data length, data[0x3c00], the 40-byte request}, out the answer's data (4 bytes holding
//      the value for a request without data); the result is the request's errno
//   1  one byte: requests go through this connection (yes)
//   5  one byte: events come through this connection (no: over the kernel event socket)
//   7  one byte: a DriverKit driver (no)
// Setting anything takes the administrator privilege, as airportd has it. The daemons' sandbox profiles know IO80211Family's class only;
// the interface names them in NativeSandboxGrantProcess instead (a patch in our kernel's IOUserClient.cpp).
class BaldurWifiUserClient : public IOUserClient {
    OSDeclareDefaultStructors(BaldurWifiUserClient)
    enum : uint32_t {kInputSize = 0x3c30, kDataAt = 8, kDataMax = 0x3c00, kRequestAt = 0x3c08, kTypeAt = kRequestAt + 16,
                     kValueAt = kRequestAt + 20, kLengthAt = kRequestAt + 24};
    bool administrator = false;

public:
    bool initWithTask(task_t owningTask, void *securityID, UInt32 type) override
    {
        if (!IOUserClient::initWithTask(owningTask, securityID, type)) return false;
        administrator = clientHasPrivilege(securityID, kIOClientPrivilegeAdministrator) == kIOReturnSuccess;
        return true;
    }
    IOReturn clientClose() override
    {
        terminate();
        return kIOReturnSuccess;
    }
    IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *, OSObject *, void *) override
    {
        switch (selector) {
        case 0: return request(args);
        case 1: return answerByte(args, 1);
        case 5:
        case 7: return answerByte(args, 0);
        default: return kIOReturnUnsupported;
        }
    }

private:
    static uint32_t word(const uint8_t *input, uint32_t at)
    {
        uint32_t value;
        memcpy(&value, input + at, sizeof value);
        return value;
    }
    static IOReturn answerByte(IOExternalMethodArguments *args, uint8_t value)
    {
        if (!args->structureOutput || args->structureOutputSize < 1) return kIOReturnBadArgument;
        *static_cast<uint8_t *>(args->structureOutput) = value;
        args->structureOutputSize = 1;
        return kIOReturnSuccess;
    }
    static bool readInput(IOExternalMethodArguments *args, uint8_t *input)
    {
        if (IOMemoryDescriptor *in = args->structureInputDescriptor) {
            if (in->getLength() != kInputSize || in->prepare() != kIOReturnSuccess) return false;
            const bool all = in->readBytes(0, input, kInputSize) == kInputSize;
            in->complete();
            return all;
        }
        if (!args->structureInput || args->structureInputSize != kInputSize) return false;
        memcpy(input, args->structureInput, kInputSize);
        return true;
    }
    static IOReturn writeOutput(IOExternalMethodArguments *args, const void *from, uint32_t bytes)
    {
        if (IOMemoryDescriptor *out = args->structureOutputDescriptor) {
            if (bytes > args->structureOutputDescriptorSize) bytes = args->structureOutputDescriptorSize;
            if (out->prepare() != kIOReturnSuccess) return kIOReturnVMError;
            const bool all = out->writeBytes(0, from, bytes) == bytes;
            out->complete();
            if (!all) return kIOReturnVMError;
            args->structureOutputDescriptorSize = bytes;
        } else if (args->structureOutput) {
            if (bytes > args->structureOutputSize) bytes = args->structureOutputSize;
            memcpy(args->structureOutput, from, bytes);
            args->structureOutputSize = bytes;
        }
        return kIOReturnSuccess;
    }
    IOReturn carryOut(IOExternalMethodArguments *args, uint8_t *input, bool set)
    {
        const uint32_t sent = word(input, 4);
        const uint32_t room = args->structureOutputDescriptor ? args->structureOutputDescriptorSize : args->structureOutputSize;
        // The framework leaves the request's own length empty: a set has as much data as it sent; a get sends the size of its buffer or,
        // for a single value, nothing and has room for four bytes.
        uint32_t length = word(input, kLengthAt);
        if (!length) length = set ? sent : sent ? (sent < room ? sent : room) : room == 4 ? 0 : room;
        if (length > kDataMax && !set) length = kDataMax;
        if (length > kDataMax || sent > kDataMax) return kIOReturnBadArgument;
        if (set && !administrator) {
            WLOG("a set request %u without the administrator privilege is refused", word(input, kTypeAt));
            return kIOReturnNotPrivileged;
        }
        memcpy(input + kLengthAt, &length, sizeof length);
        if (sent < length) memset(input + kDataAt + sent, 0, length - sent);
        int (*const handler)(unsigned long, void *, void *, uint32_t) = gKernelRequest;
        const int error = handler ? handler(set ? kSetRequest : kGetRequest, input + kRequestAt, input + kDataAt, length) : ENXIO;
        if (error || set) return static_cast<IOReturn>(error);
        const uint32_t answered = word(input, kLengthAt);
        if (!answered) return writeOutput(args, input + kValueAt, 4);
        return writeOutput(args, input + kDataAt, answered < kDataMax ? answered : static_cast<uint32_t>(kDataMax));
    }
    IOReturn request(IOExternalMethodArguments *args)
    {
        uint8_t *input = static_cast<uint8_t *>(IOMallocZeroData(kInputSize));
        if (!input) return kIOReturnNoMemory;
        IOReturn result = kIOReturnBadArgument;
        const bool read = readInput(args, input);
        const uint32_t code = word(input, 0);
        if (read && (code == kSetRequest || code == kGetRequest)) {
            result = carryOut(args, input, code == kSetRequest);
        } else {
            static unsigned told;
            if (told < 8) {
                ++told;
                WLOG("a request the framework sent is not understood: %s, code %x", read ? "read" : "wrong size", code);
            }
        }
        memset(input, 0, kInputSize);                           // it may hold a password
        __asm__ volatile("" : : "r"(input) : "memory");
        IOFreeData(input, kInputSize);
        return result;
    }
};
OSDefineMetaClassAndStructors(BaldurWifiUserClient, IOUserClient)

class BaldurWifiInterface : public IOEthernetInterface {
    OSDeclareDefaultStructors(BaldurWifiInterface)
public:
    const char *getNamePrefix() const override { return "en"; }
    // The interface's ioctls (first argument the ifnet, second the request).
    SInt32 performCommand(IONetworkController *controller, unsigned long command, void *first, void *second) override
    {
        if (command != kSetRequest && command != kGetRequest) return IOEthernetInterface::performCommand(controller, command, first, second);
        int (*const handler)(unsigned long, void *) = gRequest;
        return handler && second ? handler(command, second) : ENXIO;
    }
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type, IOUserClient **handler) override
    {
        if (type != 0) return IOEthernetInterface::newUserClient(owningTask, securityID, type, handler);
        if (!gKernelRequest) return kIOReturnNotReady;
        BaldurWifiUserClient *client = OSTypeAlloc(BaldurWifiUserClient);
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
        baldur_wifi_net_opened();
        *handler = client;
        return kIOReturnSuccess;
    }
    // Called when the network configuration names the interface. The framework finds it by the property.
    IOReturn attachToDataLinkLayer(IOOptionBits options, void *parameter) override
    {
        setInterfaceSubType(IFNET_SUBFAMILY_WIFI);
        const IOReturn result = IOEthernetInterface::attachToDataLinkLayer(options, parameter);
        WLOG("en%u is attached to the network stack: %x", getUnitNumber(), result);
        if (result != kIOReturnSuccess) return result;
        char name[16];
        snprintf(name, sizeof name, "%s%u", getNamePrefix(), getUnitNumber());
        setProperty("IOInterfaceName", name);
        return result;
    }
};
OSDefineMetaClassAndStructors(BaldurWifiInterface, IOEthernetInterface)

class BaldurWifiController : public IOEthernetController {
    OSDeclareDefaultStructors(BaldurWifiController)
    IOEthernetInterface *interface = nullptr;
    const IONetworkMedium *medium = nullptr;
    uint8_t address[6] = {};
    uint64_t speed = kGigabit;
    bool enabled = false;

public:
    static constexpr uint64_t kGigabit = 1000ull * 1000 * 1000;

    bool start(IOService *provider) override
    {
        baldur_wifi_mac(address);
        if (!IOEthernetController::start(provider)) return false;
        // One medium, "802.11 automatic": SIOCGIFMEDIA is answered from it, also while the link is down.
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
        interface->setProperty("IOBuiltin", true);
        interface->setProperty("IOPrimaryInterface", true);
        interface->setProperty("IO80211InterfaceRole", "Infrastructure");
        interface->setProperty("NativeSandboxGrantProcess",
                               "airportd,sharingd,wifivelocityd,wifip2pd,rapportd,WiFiAgent,networksetup,configd,ControlCenter,locationd");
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
    // The family's start would wait for IOBSD, which IOResources (our provider) offers only after this start: a deadlock.
    UInt32 getFeatures() const override { return kIONetworkFeatureNoBSDWait; }
    IONetworkInterface *createInterface() override
    {
        BaldurWifiInterface *made = OSTypeAlloc(BaldurWifiInterface);
        if (made && !made->init(this)) OSSafeReleaseNULL(made);
        return made;
    }
    IOReturn getHardwareAddress(IOEthernetAddress *out) override
    {
        if (!out) return kIOReturnBadArgument;
        memcpy(out->bytes, address, sizeof address);
        return kIOReturnSuccess;
    }
    // Checksums stay with macOS unless wifi-hw-csum=1 (then also in BaldurWifiNet.cpp): UniXNU-sheng uses the radio's on WCN7850, nobody
    // has tried it on this chip.
    IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) override
    {
        if (!mask) return kIOReturnBadArgument;
        *mask = 0;
        unsigned sums = 0;
        (void)PE_parse_boot_argn("wifi-hw-csum", &sums, sizeof sums);
        if (family != kChecksumFamilyTCPIP || sums != 1) return kIOReturnUnsupported;
        *mask = kChecksumTCP | kChecksumUDP | kChecksumTCPIPv6 | kChecksumUDPIPv6 | (isOutput ? 0u : static_cast<UInt32>(kChecksumIP));
        return kIOReturnSuccess;
    }
    IOReturn enable(IONetworkInterface *) override
    {
        enabled = true;
        showLink(gLink);
        return kIOReturnSuccess;
    }
    IOReturn disable(IONetworkInterface *) override
    {
        enabled = false;
        showLink(false);
        return kIOReturnSuccess;
    }
    // Without an output queue of our own this value is what the socket sees: an errno, never kIOReturnOutputDropped (1, EPERM there).
    UInt32 outputPacket(mbuf_t packet, void *) override
    {
        if (int (*const output)(mbuf_t) = gOutput) return static_cast<UInt32>(output(packet));
        freePacket(packet);
        return ENOBUFS;
    }
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }

    void linkChanged()
    {
        if (enabled) showLink(gLink);
    }
    void speedChanged(uint64_t bitsPerSecond)
    {
        const uint64_t now = bitsPerSecond > kGigabit ? bitsPerSecond : kGigabit;
        if (now == speed) return;
        speed = now;
        if (enabled && gLink) showLink(true);
    }
    ifnet_t bsdInterface() const { return interface ? interface->getIfnet() : nullptr; }

private:
    void showLink(bool up)
    {
        if (up) setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, speed);
        else setLinkStatus(kIONetworkLinkValid, nullptr);
    }
};
OSDefineMetaClassAndStructors(BaldurWifiController, IOEthernetController)

static BaldurWifiController *volatile gController;              // started and registered; it stays for good

namespace {

const char *publish()
{
    const OSSymbol *name = OSSymbol::withCString("IOEthernetController");
    const bool there = name && OSMetaClass::getMetaClassWithName(name);
    OSSafeReleaseNULL(name);
    if (!there) {
        const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.iokit.IONetworkingFamily");
        if (loaded != kOSReturnSuccess && loaded != kOSKextReturnStartStopError) return "loading IONetworkingFamily";
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return "class registration";
    baldur_wifi_ether_classes();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return "class registration";
    IOService *parent = IOService::getResourceService();
    BaldurWifiController *controller = OSTypeAlloc(BaldurWifiController);
    const char *failed = nullptr;
    if (!parent || !controller || !controller->init(nullptr)) {
        failed = "init";
    } else if (!controller->attach(parent)) {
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

void publishThread(void *, wait_result_t)
{
    if (const char *failed = publish()) {
        WLOG("en0 failed at: %s; the plain one takes its place", failed);
        if (baldur_ethernet_probe) baldur_ethernet_probe();
    } else {
        WLOG("en0 is registered as a Wi-Fi interface, address made from this tablet's chip number");
        baldur_wifi_net_attach();
    }
    (void)thread_terminate(current_thread());
}

}  // namespace

extern "C" bool baldur_wifi_ethernet_start(void)
{
    unsigned level = 0, wanted = 1;
    if (!PE_parse_boot_argn("baldur-wifi", &level, sizeof level) || level != 2) return false;
    if (PE_parse_boot_argn("en0", &wanted, sizeof wanted) && !wanted) return false;
    thread_t thread = nullptr;
    if (kernel_thread_start(publishThread, nullptr, &thread) != KERN_SUCCESS) return false;
    thread_deallocate(thread);
    return true;
}

extern "C" void baldur_wifi_ethernet_attach(int (*output)(mbuf_t), int (*request)(unsigned long, void *),
                                            int (*kernelRequest)(unsigned long, void *, void *, uint32_t))
{
    gOutput = output;
    gRequest = request;
    gKernelRequest = kernelRequest;
}

extern "C" void baldur_wifi_ethernet_link(bool up)
{
    gLink = up;
    if (BaldurWifiController *controller = gController) controller->linkChanged();
}

extern "C" void baldur_wifi_ethernet_speed(uint64_t bitsPerSecond)
{
    if (BaldurWifiController *controller = gController) controller->speedChanged(bitsPerSecond);
}

// Null until the network configuration has named the interface.
extern "C" ifnet_t baldur_wifi_ethernet_ifnet(void)
{
    BaldurWifiController *controller = gController;
    return controller ? controller->bsdInterface() : nullptr;
}
