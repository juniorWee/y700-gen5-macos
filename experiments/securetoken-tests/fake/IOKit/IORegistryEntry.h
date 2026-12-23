#pragma once
#include <IOKit/IOService.h>
extern const void *gIODTPlane;
class IORegistryEntry : public OSObject {
public:
    OSData id;
    static IORegistryEntry *fromPath(const char *, const void *) { auto *e = new IORegistryEntry; for (uint8_t i = 1; i < 9; ++i) e->id.v.push_back(i); return e; }
    OSObject *getProperty(const char *) { return &id; }
};
