// Small doubles of what NativeKeyStoreEvents.cpp and AppleKeyStoreHooks.cpp use of IOKit, for client.cpp. Not real IOKit behaviour.
#pragma once
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>
using UInt32 = uint32_t;
using IOReturn = int;
using IOByteCount = uint64_t;
using vm_size_t = unsigned long;
struct task { bool root; std::vector<std::string> entitlements; };
#define task_t task *
enum : int {
    kIOReturnSuccess = 0, kIOReturnError = (int)0xe00002bc, kIOReturnNoMemory = (int)0xe00002bd, kIOReturnBadArgument = (int)0xe00002c2,
    kIOReturnNotPrivileged = (int)0xe00002c1, kIOReturnVMError = (int)0xe00002c8, kIOReturnNotReady = (int)0xe00002d8,
    kIOReturnNoSpace = (int)0xe00002db, kIOReturnNotFound = (int)0xe00002f0,
};
class OSObject {
public:
    mutable int refs = 1;
    virtual ~OSObject() = default;
    void release() const { assert(refs > 0); if (!--refs) delete this; }
    void retain() const { ++refs; }
};
class OSDictionary : public OSObject { public: std::string match; };
class OSData : public OSObject {
public:
    std::vector<uint8_t> v;
    size_t getLength() const { return v.size(); }
    const void *getBytesNoCopy() const { return v.data(); }
};
#define OSDynamicCast(type, value) dynamic_cast<type *>(value)
class OSBoolean : public OSObject {};
extern OSBoolean *const kOSBooleanTrue;
class OSSymbol : public OSObject { public: std::string s; static const OSSymbol *withCString(const char *c) { auto *o = new OSSymbol; o->s = c; return o; } };
enum { kIODirectionIn = 1, kIODirectionOut = 2 };
class IOMemoryDescriptor : public OSObject {
public:
    std::vector<uint8_t> own;
    uint8_t *at = nullptr;
    size_t length = 0;
    int wired = 0;
    static IOMemoryDescriptor *withAddress(void *p, uint64_t n, uint32_t) { auto *d = new IOMemoryDescriptor; d->at = (uint8_t *)p; d->length = n; return d; }
    size_t getLength() const { return length; }
    IOReturn prepare() { ++wired; return 0; }
    IOReturn complete() { assert(wired > 0); --wired; return 0; }
    size_t readBytes(size_t o, void *p, size_t n) { assert(wired && o + n <= length); memcpy(p, at + o, n); return n; }
    size_t writeBytes(size_t o, const void *p, size_t n) { assert(wired && o + n <= length); memcpy(at + o, p, n); return n; }
};
struct IOExternalMethodArguments {
    const uint64_t *scalarInput = nullptr; uint32_t scalarInputCount = 0;
    const void *structureInput = nullptr; uint32_t structureInputSize = 0; IOMemoryDescriptor *structureInputDescriptor = nullptr;
    uint64_t *scalarOutput = nullptr; uint32_t scalarOutputCount = 0;
    void *structureOutput = nullptr; uint32_t structureOutputSize = 0;
    IOMemoryDescriptor *structureOutputDescriptor = nullptr; uint32_t structureOutputDescriptorSize = 0;
};
struct IOExternalMethodDispatch {};
class IOService;
#define kIOClientPrivilegeAdministrator "root"
extern unsigned g_entitlementReads;
class IOUserClient : public OSObject {
public:
    virtual bool initWithTask(task_t, void *, UInt32, OSDictionary *) { return true; }
    bool attach(IOService *) { return true; }
    void detach(IOService *) {}
    virtual bool start(IOService *) { return true; }
    void terminate() {}
    virtual IOReturn clientClose() { return 0; }
    virtual IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch * = nullptr, OSObject * = nullptr, void * = nullptr) = 0;
    static IOReturn clientHasPrivilege(void *token, const char *name) {
        assert(!strcmp(name, "root"));
        ++g_entitlementReads;
        return ((task *)token)->root ? kIOReturnSuccess : kIOReturnNotPrivileged;
    }
    static OSObject *copyClientEntitlement(task_t t, const char *name) {
        ++g_entitlementReads;
        for (auto &e : t->entitlements) if (e == name) { kOSBooleanTrue->retain(); return kOSBooleanTrue; }
        for (auto &e : t->entitlements) if (e == std::string(name) + "=text") return new OSObject;      // there, but not "true"
        return nullptr;
    }
};
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, base)
class IOService : public OSObject {
public:
    virtual bool start(IOService *) { return true; }
    virtual void stop(IOService *) {}
    void setName(const char *) {}
    bool setProperty(const char *, bool) { return true; }
    void registerService() {}
    virtual IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) { return kIOReturnError; }
    virtual IOReturn newUserClient(task_t, void *, UInt32, IOUserClient **) { return kIOReturnError; }
    virtual IOReturn callPlatformFunction(const OSSymbol *, bool, void *, void *, void *, void *) { return kIOReturnError; }
    static OSDictionary *serviceMatching(const char *name) { auto *d = new OSDictionary; d->match = name; return d; }
    static IOService *copyMatchingService(OSDictionary *match);
};
