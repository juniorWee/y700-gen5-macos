#pragma once
#include <IOKit/IOService.h>
void *IOMallocData(size_t n);
void IOFreeData(void *p, size_t n);
void IOLog(const char *format, ...) __attribute__((format(printf, 1, 2)));
