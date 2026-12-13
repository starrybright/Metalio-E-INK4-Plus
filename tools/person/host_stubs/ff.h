// Minimal FatFs stub for host tests (upstream v2.0.90 removed emulator esp_compat).
#pragma once
#include <cstdint>
using WCHAR = uint16_t;
static inline uint32_t ff_oem2uni(WCHAR oem, int) { return oem; }
