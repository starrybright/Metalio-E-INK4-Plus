#pragma once

// Wi-Fi 訊號等級判定（純函式，供主機測試）。
//
// 狀態列每秒取樣一次 RSSI，門檻附近 ±2-3 dB 的正常抖動會讓圖示在
// 強/中/弱之間反覆翻轉，每次翻轉都是一幀電子紙刷新。故等級切換加
// ±3 dB 遲滯：跨門檻須越過門檻再 3 dB 才切換，門檻兩側形成 6 dB
// 死區，抖動不翻轉；真正的大變化（跨兩級、斷線重連）不經時間延遲，
// 越過死區當幀即反映。斷線/配網/切換介質時由呼叫端 Reset，重連後
// 以原始門檻即時顯示，不被舊等級拖住。

enum class WifiSignalLevel : int {
    Weak = 0,
    Fair = 1,
    Strong = 2,
};

struct WifiSignalHysteresis {
    int level = -1;  // 目前顯示等級（WifiSignalLevel）；-1 為尚未判定
};

static constexpr int kWifiFairThresholdDbm = -70;    // 弱/中門檻
static constexpr int kWifiStrongThresholdDbm = -60;  // 中/強門檻
static constexpr int kWifiHysteresisDb = 3;

static inline WifiSignalLevel WifiSignalLevelRaw(int rssi) {
    if (rssi >= kWifiStrongThresholdDbm) {
        return WifiSignalLevel::Strong;
    }
    return rssi >= kWifiFairThresholdDbm ? WifiSignalLevel::Fair : WifiSignalLevel::Weak;
}

static inline void WifiSignalHysteresisReset(WifiSignalHysteresis& state) {
    state.level = -1;
}

// 以新取樣推進遲滯狀態並回傳應顯示的等級。
static inline WifiSignalLevel WifiSignalLevelStep(WifiSignalHysteresis& state, int rssi) {
    if (state.level < 0) {
        state.level = static_cast<int>(WifiSignalLevelRaw(rssi));
        return static_cast<WifiSignalLevel>(state.level);
    }
    // thresholds[level] 為進入該等級的門檻；上升須達門檻+遲滯，
    // 下降須跌破門檻-遲滯，兩級跳變在同一幀內連續跨越。
    static constexpr int thresholds[] = {0, kWifiFairThresholdDbm, kWifiStrongThresholdDbm};
    while (state.level < static_cast<int>(WifiSignalLevel::Strong) &&
           rssi >= thresholds[state.level + 1] + kWifiHysteresisDb) {
        ++state.level;
    }
    while (state.level > static_cast<int>(WifiSignalLevel::Weak) &&
           rssi < thresholds[state.level] - kWifiHysteresisDb) {
        --state.level;
    }
    return static_cast<WifiSignalLevel>(state.level);
}
