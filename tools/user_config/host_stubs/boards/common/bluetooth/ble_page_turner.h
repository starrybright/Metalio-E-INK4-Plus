#pragma once
#include <cstddef>
#include <cstdint>
constexpr int kBlePageTurnerMaxDevices = 6;
static inline bool BlePageTurnerProfilesValid(const uint8_t*, size_t) { return true; }
