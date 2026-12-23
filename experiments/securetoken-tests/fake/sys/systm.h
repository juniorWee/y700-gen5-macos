#pragma once
#include <cstddef>
#include <cstdint>
using user_addr_t = uint64_t;
extern "C" int copyin(user_addr_t from, void *to, size_t n);
