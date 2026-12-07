#pragma once
#include <cstdint>
#include "config.h"
enum class PowerNeed : uint8_t { StandbyInhibit };
class PowerNeedHold {
public:
    explicit PowerNeedHold(PowerNeed) {}
    PowerNeedHold(const PowerNeedHold&) = delete;
    PowerNeedHold& operator=(const PowerNeedHold&) = delete;
};
inline constexpr int kPowerPolicyNetGraceOptionsSec[] = BOARD_NET_GRACE_OPTIONS_SECONDS;
inline constexpr int kPowerPolicyStandbyOffOptionsSec[] = BOARD_STANDBY_OFF_OPTIONS_SECONDS;
