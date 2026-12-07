#pragma once
#include <cstddef>
#include <cstdint>
bool WriteFileAtomic(const char* path, const uint8_t* data, size_t len);
