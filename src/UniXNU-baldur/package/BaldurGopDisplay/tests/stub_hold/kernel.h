// SPDX-License-Identifier: BSD-2-Clause-Patent
// Just enough of the kernel for tests/panel_hold.cpp to run PanelHold.cpp on a Mac.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
constexpr uint32_t kIOMessageServicePropertyChange = 0xe0000130;
struct OSObject {virtual ~OSObject() {}};
struct OSNumber : OSObject {uint32_t v; explicit OSNumber(uint32_t n) : v(n) {} uint32_t unsigned32BitValue() const {return v;}};
struct OSBoolean : OSObject {bool v; explicit OSBoolean(bool n) : v(n) {} bool isTrue() const {return v;}};
class OSDictionary : public OSObject {
public:
    std::map<std::string, OSObject *> all;
    OSObject *getObject(const char *key) const {const auto at = all.find(key); return at == all.end() ? nullptr : at->second;}
};
class IOService : public OSObject {
public:
    std::map<std::string, uint32_t> properties;
    unsigned messages = 0;
    bool setProperty(const char *key, unsigned long long value, unsigned) {properties[key] = uint32_t(value); return true;}
    bool setProperty(const char *key, bool value) {properties[key] = value; return true;}
    void removeProperty(const char *key) {properties.erase(key);}
    int messageClients(uint32_t type) {messages += type == kIOMessageServicePropertyChange; return 0;}
};
#define OSDynamicCast(type, object) dynamic_cast<type *>(object)
extern "C" int PE_parse_boot_argn(const char *name, void *out, int bytes);
extern "C" void testLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
#define IOLog testLog
