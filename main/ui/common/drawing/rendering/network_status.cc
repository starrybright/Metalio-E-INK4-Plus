#include <font_awesome.h>
#include "network_status.h"
#include "network_signal.h"
#include "assets/lang_config.h"

const char* UiNetworkIcon(const NetworkStatus& status) {
    // Wi-Fi 等級遲滯狀態：狀態列圖示為全域單一顯示，僅 UI 任務呼叫。
    // 非 Ready（斷線/掃描/連線中/配網）或切換介質時重置，重連即時顯示。
    static WifiSignalHysteresis wifi_hysteresis;
    if (status.kind == NetworkKind::Wifi) {
        if (status.phase == NetworkPhase::Provisioning) {
            WifiSignalHysteresisReset(wifi_hysteresis);
            return FONT_AWESOME_WIFI;
        }
        if (status.phase != NetworkPhase::Ready) {
            WifiSignalHysteresisReset(wifi_hysteresis);
            return FONT_AWESOME_PLANE;
        }
        switch (WifiSignalLevelStep(wifi_hysteresis, status.signal)) {
            case WifiSignalLevel::Strong:
                return FONT_AWESOME_WIFI;
            case WifiSignalLevel::Fair:
                return FONT_AWESOME_WIFI_FAIR;
            default:
                return FONT_AWESOME_WIFI_WEAK;
        }
    }
    WifiSignalHysteresisReset(wifi_hysteresis);
    if (status.phase == NetworkPhase::Disabled) {
        return FONT_AWESOME_PLANE;
    }
    if (status.phase != NetworkPhase::Ready || status.signal < 0 || status.signal > 31) {
        return FONT_AWESOME_SIGNAL_OFF;
    }
    if (status.signal <= 9) {
        return FONT_AWESOME_SIGNAL_WEAK;
    }
    if (status.signal <= 14) {
        return FONT_AWESOME_SIGNAL_FAIR;
    }
    return status.signal <= 19 ? FONT_AWESOME_SIGNAL_GOOD : FONT_AWESOME_SIGNAL_STRONG;
}

const char* UiNetworkBusyText(const NetworkStatus& status) {
    if (status.phase == NetworkPhase::Scanning) {
        return LangString_WIFI_STATUS_SCANNING;
    }
    if (status.phase != NetworkPhase::Connecting) {
        return nullptr;
    }
    return status.kind == NetworkKind::Wifi ? LangString_WIFI_STATUS_CONNECTING : LangString_REGISTERING_NETWORK;
}
