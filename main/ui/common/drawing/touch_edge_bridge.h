/**
 * @file touch_edge_bridge.h
 * @brief 按住中底緣採樣遺失橋接純函式（89.29 螢幕最下緣修復）。
 *
 * 拇指按住螢幕最下緣時，質心滑出感測區會讓 FT6336U 短暫不回報
 * 觸點；直接合成 RELEASED 會誤取消按住說話等長按。橋接規則：
 * 追蹤中、最後觸點在底緣區（uy >= log_h - 40）、距最後 pressed
 * 樣本 <150ms 時，維持回報 PRESSED（最後座標）等待採樣回來；
 * 逾時或非底緣區維持即時 RELEASED。
 */
#ifndef TOUCH_EDGE_BRIDGE_H
#define TOUCH_EDGE_BRIDGE_H

static constexpr int kTouchEdgeBridgeMs = 150;
static constexpr int kTouchEdgeBridgeBottomPx = 40;

struct TouchEdgeBridgeResult {
    bool report_pressed;  // 本次回報 PRESSED（真實或橋接）
    bool release_now;     // 本次應走 RELEASED 路徑
};

/**
 * @param tracking     LVGL 側是否正在追蹤這次按壓
 * @param pressed      本次採樣是否為按下
 * @param last_uy      最後 pressed 樣本的 UI y（無樣本時傳 -1）
 * @param log_h        UI 邏輯高度（DisplayUiLogH）
 * @param elapsed_ms   距最後 pressed 樣本的毫秒數
 */
inline TouchEdgeBridgeResult TouchEdgeBridgeStep(bool tracking, bool pressed, int last_uy, int log_h,
                                                 long elapsed_ms) {
    if (pressed) {
        return {true, false};
    }
    if (!tracking) {
        return {false, true};
    }
    const bool bottom_zone = last_uy >= log_h - kTouchEdgeBridgeBottomPx;
    if (bottom_zone && elapsed_ms < kTouchEdgeBridgeMs) {
        return {true, false};
    }
    return {false, true};
}

#endif  // TOUCH_EDGE_BRIDGE_H
