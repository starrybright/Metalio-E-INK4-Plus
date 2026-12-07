#pragma once
#include <cstdint>

// IME 語言切換的純邏輯（主機可測）：勾選組合、循環順序、切換鍵標籤、防連點。
// 循環站點依勾選結果：注音 → 拼音 → 英文小寫 → 英文大寫（英文勾選含兩站）。
// zh-TW 切換鍵顯示「下一個語言」；zh-CN 顯示目前模式（維持原行為）。

struct ImeModeState {
    bool zhuyin = false;     // 注音模式（僅 zh-TW）
    bool chinese = true;     // 中文模式（注音與拼音皆為 true）
    bool uppercase = false;  // 英文大寫
};

// 輸入法勾選（設定＞語言＞輸入法；至少保留一種，由設定層保證）。
struct ImeEnabled {
    bool zhuyin = true;
    bool pinyin = true;
    bool english = true;
};

enum class ImeStop : uint8_t { kZhuyin, kPinyin, kLower, kUpper };

// 切換鍵標籤種類。
enum class ImeModeLabel : uint8_t {
    kZhuyin,    // 注音
    kPinyin,    // 拼音
    kEnglish,   // 英文（zh-TW 下一個語言）
    kAbcLower,  // abc
    kAbcUpper,  // ABC
    kChineseCn, // 中（zh-CN 目前模式）
};

inline ImeStop ImeStopOf(ImeModeState s) {
    if (s.zhuyin) {
        return ImeStop::kZhuyin;
    }
    if (s.chinese) {
        return ImeStop::kPinyin;
    }
    return s.uppercase ? ImeStop::kUpper : ImeStop::kLower;
}

inline ImeModeState ImeStateOf(ImeStop stop) {
    switch (stop) {
        case ImeStop::kZhuyin:
            return {true, true, false};
        case ImeStop::kPinyin:
            return {false, true, false};
        case ImeStop::kLower:
            return {false, false, false};
        case ImeStop::kUpper:
            return {false, false, true};
    }
    return {false, true, false};
}

// 依勾選列出循環站點（順序 注音→拼音→英文小寫→英文大寫）。回傳站點數。
inline int ImeStops(bool traditional, ImeEnabled enabled, ImeStop out[4]) {
    int n = 0;
    if (traditional && enabled.zhuyin) {
        out[n++] = ImeStop::kZhuyin;
    }
    if (enabled.pinyin) {
        out[n++] = ImeStop::kPinyin;
    }
    if (enabled.english) {
        out[n++] = ImeStop::kLower;
        out[n++] = ImeStop::kUpper;
    }
    return n;
}

// 目前模式被取消勾選時，落到第一個已勾選的（順序 注音→拼音→英文）。
inline ImeModeState ImeResolveEnabled(ImeModeState s, bool traditional, ImeEnabled enabled) {
    ImeStop stops[4];
    const int n = ImeStops(traditional, enabled, stops);
    if (n == 0) {
        return s;  // 設定層保證至少一種；防禦性保留現況
    }
    const ImeStop current = ImeStopOf(s);
    for (int i = 0; i < n; ++i) {
        if (stops[i] == current) {
            return s;
        }
    }
    return ImeStateOf(stops[0]);
}

inline ImeModeState ImeCycleNext(ImeModeState s, bool traditional, ImeEnabled enabled) {
    ImeStop stops[4];
    const int n = ImeStops(traditional, enabled, stops);
    if (n == 0) {
        return s;
    }
    const ImeStop current = ImeStopOf(ImeResolveEnabled(s, traditional, enabled));
    for (int i = 0; i < n; ++i) {
        if (stops[i] == current) {
            return ImeStateOf(stops[(i + 1) % n]);
        }
    }
    return ImeStateOf(stops[0]);
}

// 站點數 ≤1 時切換鍵隱藏（只勾注音或只勾拼音；只勾英文有 abc/ABC 兩站，仍顯示）。
inline bool ImeSwitchKeyVisible(bool traditional, ImeEnabled enabled) {
    ImeStop stops[4];
    return ImeStops(traditional, enabled, stops) > 1;
}

// 切換鍵應顯示的標籤。zh-TW：下一個語言（點下去會變成的模式；
// 英文大寫→小寫時顯示 abc，其餘切到英文小寫顯示「英文」）。
// zh-CN：目前模式（維持原行為）。
inline ImeModeLabel ImeSwitchKeyLabel(ImeModeState s, bool traditional, ImeEnabled enabled) {
    if (!traditional) {
        if (s.chinese) {
            return ImeModeLabel::kChineseCn;
        }
        return s.uppercase ? ImeModeLabel::kAbcUpper : ImeModeLabel::kAbcLower;
    }
    const ImeStop next = ImeStopOf(ImeCycleNext(s, true, enabled));
    switch (next) {
        case ImeStop::kZhuyin:
            return ImeModeLabel::kZhuyin;
        case ImeStop::kPinyin:
            return ImeModeLabel::kPinyin;
        case ImeStop::kUpper:
            return ImeModeLabel::kAbcUpper;
        case ImeStop::kLower:
            return ImeStopOf(s) == ImeStop::kUpper ? ImeModeLabel::kAbcLower : ImeModeLabel::kEnglish;
    }
    return ImeModeLabel::kZhuyin;
}

// 語言切換防連點：第一次必接受，之後 250ms 內忽略重複切換。
// 取代舊的電子紙刷新守門（該守門防的是候選字未落墨誤觸，
// 語言切換不選候選字、不受影響，卻讓鍵盤剛出現時第一下被吞）。
struct ImeSwitchDebounce {
    static constexpr uint32_t kWindowMs = 250;
    uint32_t last_ms = 0;
    bool valid = false;

    bool Accept(uint32_t now_ms) {
        if (valid && static_cast<uint32_t>(now_ms - last_ms) < kWindowMs) {
            return false;
        }
        last_ms = now_ms;
        valid = true;
        return true;
    }
};
