#pragma once
// Host-test stub: upstream user_config.cc now clears Wi-Fi via SsidManager.
class SsidManager {
public:
    static SsidManager& GetInstance() { static SsidManager s; return s; }
    bool Clear(bool) { return true; }
};
