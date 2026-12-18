#pragma once
// Host fake: mount state controlled by the test via FakeSdSetMounted /
// FakeSdBumpGeneration (declared in fake_sd.h).
unsigned SdAccessMountGeneration();
class SdAccessTransaction {
public:
    SdAccessTransaction();
    ~SdAccessTransaction() = default;
    explicit operator bool() const { return admitted_; }
    SdAccessTransaction(const SdAccessTransaction&) = delete;
    SdAccessTransaction& operator=(const SdAccessTransaction&) = delete;
private:
    bool admitted_;
};

// Upstream v2.0.93 additions used by user_config.cc reset flow.
#include <cstdint>
enum class StorageErrorCode : uint8_t {
    None = 0, NotReady = 1, Busy = 2, UsbOwned = 3, Timeout = 4,
    NotFound = 5, AccessDenied = 6, NoSpace = 7, ReadOnly = 8,
    NoMemory = 9, InvalidArgument = 10, Io = 11,
};
struct StorageError {
    StorageErrorCode code = StorageErrorCode::None;
    explicit operator bool() const { return code != StorageErrorCode::None; }
};
StorageError SdAccessStatus();
void SdAccessQuiesce();
void SdAccessResume();
class SdAccessTransition {
public:
    explicit SdAccessTransition(unsigned timeout_ms = 1000);
    ~SdAccessTransition() = default;
    explicit operator bool() const { return admitted_; }
    SdAccessTransition(const SdAccessTransition&) = delete;
    SdAccessTransition& operator=(const SdAccessTransition&) = delete;
private:
    bool admitted_;
};
