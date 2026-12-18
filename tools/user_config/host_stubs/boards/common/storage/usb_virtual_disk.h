#pragma once
// Host-test stub for upstream v2.0.93 user_config.cc reset flow.
class UsbVirtualDisk {
public:
    static const UsbVirtualDisk& GetInstance() { static UsbVirtualDisk s; return s; }
    bool IsBusy() const { return false; }
    bool IsGadgetActive() const { return false; }
};
