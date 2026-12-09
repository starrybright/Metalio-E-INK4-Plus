#pragma once

// 觸控 PTT 的 PRESS_LOST 容錯判定（純函式，供主機測試）。
//
// 背景（89.22）：Abel 實機回報「按按鈕中下方沒反應、按文字中上方才
// 觸發」且中下方完全無震動，證明觸點從未落進熱區——主因是觸控 Y 在
// 底部向下偏差（回報座標落在熱區下方甚至內容區外被拒絕），熱區僅
// 85px 高、漂移即 PRESS_LOST 取消臂聽是次因。主修法是熱區改為 scr
// 前景物件、向下擴至螢幕底緣並加 LV_OBJ_FLAG_PRESS_LOCK，觸控層邊緣
// 夾限（含按下起始）與 Y 校準管線；本函式是 PRESS_LOST 的第二道防線：
// PRESS_LOST 到達時若手指物理上仍按下（TouchUiFingerIsDown），且觸點
// 仍在熱區上下各擴 kAssistantPttPressLostMarginPx 的範圍內，視為短暫
// 命中遺失而忽略（不取消臂聽）；手指已抬起或觸點明顯離開熱區時維持
// 原取消行為。無觸點資訊時，只要手指仍按下即容錯（寧可等真正的
// RELEASED，也不誤取消臂聽）。

// PRESS_LOST 容錯的縱向擴展量（px，熱區上下各擴此值）。
constexpr int kAssistantPttPressLostMarginPx = 48;

// 是否忽略此次 PRESS_LOST（true = 容錯、不取消臂聽）。
// hx1/hy1/hx2/hy2 為熱區矩形（含端點，螢幕座標）；margin_px 只擴縱向，
// 橫向須仍落在熱區 x 範圍內（漂移到相機/貓爪區即取消）。
constexpr bool AssistantPttPressLostTolerated(bool finger_down, bool has_point, int px, int py, int hx1, int hy1,
                                              int hx2, int hy2, int margin_px) {
    if (!finger_down) {
        return false;  // 手指已抬起：PRESS_LOST 即真實結束，取消臂聽。
    }
    if (!has_point) {
        return true;  // 無觸點資訊：手指仍按下即容錯，等 RELEASED 收尾。
    }
    return px >= hx1 && px <= hx2 && py >= hy1 - margin_px && py <= hy2 + margin_px;
}
