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
