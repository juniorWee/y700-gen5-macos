/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* What BaldurLight.cpp uses of the kernel, for light_host.cpp. Apple's class is a C++ class here whose table really gets copied. */
#pragma once
#include <map>
#include <new>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

typedef uint32_t UInt32, IOOptionBits;
typedef int IOReturn, OSReturn;
enum {kIOReturnSuccess = 0, kOSReturnSuccess = 0, kIOReturnBadArgument = 1, kIOReturnUnsupported = 2};
void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
bool PE_parse_boot_argn(const char *name, void *value, int bytes);
inline uint64_t mach_absolute_time() {return 5;}

struct OSObject {
    static void *operator new(size_t n) {return ::operator new(n);}
    static void *operator new(size_t, void *at) {return at;}
    virtual ~OSObject() {}
    void retain() {}
    void release() {}
};
struct OSString : OSObject {
    std::string s;
    static OSString *withCString(const char *t) {OSString *n = new OSString; n->s = t; return n;}
    const char *getCStringNoCopy() const {return s.c_str();}
    unsigned getLength() const {return unsigned(s.size());}
};
typedef OSString OSSymbol;
struct OSNumber : OSObject {
    uint64_t v;
    static OSNumber *withNumber(uint64_t n, unsigned) {OSNumber *o = new OSNumber; o->v = n; return o;}
    uint32_t unsigned32BitValue() const {return uint32_t(v);}
};
struct OSBoolean : OSObject {};
extern OSBoolean *const kOSBooleanTrue;
struct OSDictionary : OSObject {
    std::map<std::string, OSObject *> all;
    static OSDictionary *withCapacity(unsigned) {return new OSDictionary;}
    bool setObject(const char *k, OSObject *o) {all[k] = o; return true;}
    OSObject *getObject(const char *k) const {const auto it = all.find(k); return it == all.end() ? nullptr : it->second;}
};
struct OSArray : OSObject {
    std::vector<OSObject *> all;
    static OSArray *withCapacity(unsigned) {return new OSArray;}
    bool setObject(OSObject *o) {all.push_back(o); return true;}
};
struct OSIterator : OSObject {std::vector<OSObject *> all; size_t at = 0; OSObject *getNextObject() {return at < all.size() ? all[at++] : nullptr;}};
#define OSDynamicCast(type, object) dynamic_cast<type *>(object)
#define OSSafeReleaseNULL(object) ((object) = nullptr)

struct OSMetaClass {
    const char *name;
    unsigned size;
    OSMetaClass(const char *n, const OSMetaClass *, unsigned s) : name(n), size(s) {}
    virtual ~OSMetaClass() {}
    virtual OSObject *alloc() const = 0;
    unsigned getClassSize() const {return size;}
    static const OSMetaClass *getMetaClassWithName(const OSSymbol *);
    static void *preModLoad(const char *) {static int h; return &h;}
    static OSReturn postModLoad(void *) {return 0;}
};
inline OSReturn OSKextLoadKextWithIdentifier(const char *) {return 1;}

struct IOService : OSObject {                                       // the table: 0 and 1 destructors, then in this order
    std::map<std::string, OSObject *> shown;
    IOService *provider = nullptr;
    bool registered = false;
    virtual const OSMetaClass *getMetaClass() const {return nullptr;}       // 2
    virtual bool init() {return true;}
    virtual bool attach(IOService *p) {provider = p; return true;}
    virtual void detach(IOService *) {provider = nullptr;}
    virtual bool start(IOService *) {return true;}                          // 6
    virtual IOReturn setProperties(OSObject *) {return kIOReturnUnsupported;}
    void registerService() {registered = true;}
    bool setProperty(const char *k, OSObject *o) {shown[k] = o; return true;}
    bool setProperty(const char *k, uint64_t v, unsigned bits) {return setProperty(k, OSNumber::withNumber(v, bits));}
    OSObject *getProperty(const char *k) const {const auto it = shown.find(k); return it == shown.end() ? nullptr : it->second;}
    OSObject *copyProperty(const char *k) const {return getProperty(k);}
    static IOService *getPlatform() {static IOService p; return &p;}
    static OSDictionary *serviceMatching(const char *name) {OSDictionary *d = new OSDictionary; d->setObject("class", OSString::withCString(name)); return d;}
    static OSDictionary *nameMatching(const char *name) {return serviceMatching(name);}
    static OSIterator *getMatchingServices(OSDictionary *);
};
#define OSTypeAlloc(type) new type
#define OSDeclareDefaultStructors(name)
#define OSDefineMetaClassAndStructors(name, super)
struct kmod_info_t {char name[4];};
