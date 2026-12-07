#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Test controls for the fake NVS / SD environment.
void FakeNvsReset();
void FakeNvsSetI32(const char* ns, const char* key, int32_t value);
void FakeNvsSetU8(const char* ns, const char* key, uint8_t value);
void FakeNvsSetStr(const char* ns, const char* key, const char* value);
bool FakeNvsGetI32(const char* ns, const char* key, int32_t& value);
bool FakeNvsGetU8(const char* ns, const char* key, uint8_t& value);
bool FakeNvsGetStr(const char* ns, const char* key, std::string& value);
bool FakeNvsHasKey(const char* ns, const char* key);

void FakeSdReset();
void FakeSdSetMounted(bool mounted);
void FakeSdBumpGeneration();
bool FakeSdWriteFile(const char* path, const std::string& content);
bool FakeSdReadFile(const char* path, std::string& content);
