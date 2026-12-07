// Host tests for IME language-cycle logic (zhuyin keyboard v3 + IME selection, 89.8 rebuild).
// Build: g++ -std=c++17 -I main tools/ime/zh_TW/test_ime_mode_cycle.cc -o /tmp/test_ime_mode_cycle
#include <cstdio>
#include "infra/ime/ime_mode_cycle.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

static bool Same(ImeModeState a, ImeModeState b) {
    return a.zhuyin == b.zhuyin && a.chinese == b.chinese && a.uppercase == b.uppercase;
}

int main() {
    const ImeModeState zhuyin{true, true, false};
    const ImeModeState pinyin{false, true, false};
    const ImeModeState lower{false, false, false};
    const ImeModeState upper{false, false, true};
    const ImeEnabled all{true, true, true};

    // zh-TW all enabled: cycle 注音 → 拼音 → 英文小寫 → 英文大寫 → 注音
    Check("tw all cycle zhuyin->pinyin", Same(ImeCycleNext(zhuyin, true, all), pinyin));
    Check("tw all cycle pinyin->lower", Same(ImeCycleNext(pinyin, true, all), lower));
    Check("tw all cycle lower->upper", Same(ImeCycleNext(lower, true, all), upper));
    Check("tw all cycle upper->zhuyin", Same(ImeCycleNext(upper, true, all), zhuyin));
    Check("tw all label zhuyin shows pinyin", ImeSwitchKeyLabel(zhuyin, true, all) == ImeModeLabel::kPinyin);
    Check("tw all label pinyin shows english", ImeSwitchKeyLabel(pinyin, true, all) == ImeModeLabel::kEnglish);
    Check("tw all label lower shows ABC", ImeSwitchKeyLabel(lower, true, all) == ImeModeLabel::kAbcUpper);
    Check("tw all label upper shows zhuyin", ImeSwitchKeyLabel(upper, true, all) == ImeModeLabel::kZhuyin);
    Check("tw all switch visible", ImeSwitchKeyVisible(true, all));

    // zh-TW zhuyin+english: 注音 → abc → ABC → 注音
    const ImeEnabled ze{true, false, true};
    Check("tw ze cycle zhuyin->lower", Same(ImeCycleNext(zhuyin, true, ze), lower));
    Check("tw ze cycle lower->upper", Same(ImeCycleNext(lower, true, ze), upper));
    Check("tw ze cycle upper->zhuyin", Same(ImeCycleNext(upper, true, ze), zhuyin));
    Check("tw ze label zhuyin shows english", ImeSwitchKeyLabel(zhuyin, true, ze) == ImeModeLabel::kEnglish);
    Check("tw ze label lower shows ABC", ImeSwitchKeyLabel(lower, true, ze) == ImeModeLabel::kAbcUpper);
    Check("tw ze label upper shows zhuyin", ImeSwitchKeyLabel(upper, true, ze) == ImeModeLabel::kZhuyin);
    Check("tw ze switch visible", ImeSwitchKeyVisible(true, ze));

    // zh-TW only zhuyin: single stop, switch hidden, cycle stays
    const ImeEnabled zonly{true, false, false};
    Check("tw zonly switch hidden", !ImeSwitchKeyVisible(true, zonly));
    Check("tw zonly cycle stays zhuyin", Same(ImeCycleNext(zhuyin, true, zonly), zhuyin));
    Check("tw zonly resolve pinyin->zhuyin", Same(ImeResolveEnabled(pinyin, true, zonly), zhuyin));
    Check("tw zonly resolve lower->zhuyin", Same(ImeResolveEnabled(lower, true, zonly), zhuyin));

    // zh-TW only english: abc/ABC two stops, switch visible, labels abc<->ABC
    const ImeEnabled eonly{false, false, true};
    Check("tw eonly switch visible", ImeSwitchKeyVisible(true, eonly));
    Check("tw eonly cycle lower->upper", Same(ImeCycleNext(lower, true, eonly), upper));
    Check("tw eonly cycle upper->lower", Same(ImeCycleNext(upper, true, eonly), lower));
    Check("tw eonly label lower shows ABC", ImeSwitchKeyLabel(lower, true, eonly) == ImeModeLabel::kAbcUpper);
    Check("tw eonly label upper shows abc", ImeSwitchKeyLabel(upper, true, eonly) == ImeModeLabel::kAbcLower);
    Check("tw eonly resolve zhuyin->lower", Same(ImeResolveEnabled(zhuyin, true, eonly), lower));

    // zh-TW only pinyin: single stop, switch hidden
    const ImeEnabled ponly{false, true, false};
    Check("tw ponly switch hidden", !ImeSwitchKeyVisible(true, ponly));
    Check("tw ponly resolve zhuyin->pinyin", Same(ImeResolveEnabled(zhuyin, true, ponly), pinyin));

    // Resolve: current mode unchecked falls to first checked (注音→拼音→英文 order)
    Check("tw resolve zhuyin unchecked -> pinyin",
          Same(ImeResolveEnabled(zhuyin, true, {false, true, true}), pinyin));
    Check("tw resolve pinyin unchecked stays zhuyin",
          Same(ImeResolveEnabled(zhuyin, true, ze), zhuyin));
    Check("tw resolve english unchecked -> zhuyin",
          Same(ImeResolveEnabled(lower, true, {true, true, false}), zhuyin));
    Check("tw resolve enabled state unchanged", Same(ImeResolveEnabled(pinyin, true, all), pinyin));

    // zh-CN unchanged labels (current mode), cycle respects enabled
    Check("cn all cycle chinese->lower", Same(ImeCycleNext(pinyin, false, all), lower));
    Check("cn all cycle upper->chinese", Same(ImeCycleNext(upper, false, all), pinyin));
    Check("cn label chinese", ImeSwitchKeyLabel(pinyin, false, all) == ImeModeLabel::kChineseCn);
    Check("cn label lower", ImeSwitchKeyLabel(lower, false, all) == ImeModeLabel::kAbcLower);
    Check("cn label upper", ImeSwitchKeyLabel(upper, false, all) == ImeModeLabel::kAbcUpper);
    Check("cn pinyin-only switch hidden", !ImeSwitchKeyVisible(false, ponly));
    Check("cn english-only switch visible", ImeSwitchKeyVisible(false, eonly));
    Check("cn resolve chinese unchecked -> lower",
          Same(ImeResolveEnabled(pinyin, false, eonly), lower));

    // Debounce: first tap always accepted (regression: old EPD guard ate it)
    ImeSwitchDebounce d;
    Check("debounce first tap at t=0 accepted", d.Accept(0));
    Check("debounce repeat at +100ms rejected", !d.Accept(100));
    Check("debounce repeat at +249ms rejected", !d.Accept(249));
    Check("debounce at +250ms accepted", d.Accept(250));
    Check("debounce window restarts", !d.Accept(400));
    Check("debounce later accepted", d.Accept(1000));
    ImeSwitchDebounce fresh;
    Check("debounce fresh instance first tap accepted", fresh.Accept(123456));

    std::printf("TOTAL: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
