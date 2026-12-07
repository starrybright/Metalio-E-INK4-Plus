#pragma once
#include <cstddef>
#include <cstdint>
static inline bool FirmwarePsramCanAllocate(size_t, size_t = 0) { return true; }
static inline bool FirmwareReadAllocationFailures(uint32_t& count) { count = 0; return true; }
