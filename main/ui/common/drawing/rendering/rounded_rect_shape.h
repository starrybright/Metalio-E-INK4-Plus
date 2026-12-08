#pragma once

// 圓角矩形形狀判定（89.14）：待機資訊卡逐卡重畫後，圓角外側像素在
// draw buffer 裡是畫面背景值而非桌布，adapter 須以重畫前保存的桌布像素
// 還原；此處判定像素是否落在圓角矩形之外（座標相對矩形左上角，
// w/h 為矩形寬高，radius 為圓角半徑）。
// 以像素中心到角圓心的距離判定（倍增座標避免浮點）；圓心內縮 radius，
// 與 LVGL 圓角矩形的幾何一致。radius 夾取至 min(w,h)/2，0 時退化為直角矩形。
inline bool UiPixelOutsideRoundedRect(int x, int y, int w, int h, int radius) {
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x >= w || y >= h) {
        return true;
    }
    int r = radius < 0 ? 0 : radius;
    const int max_r = (w < h ? w : h) / 2;
    if (r > max_r) {
        r = max_r;
    }
    if (r == 0) {
        return false;
    }
    int cx = 0;
    int cy = 0;
    if (x < r && y < r) {
        cx = 2 * r;
        cy = 2 * r;
    } else if (x >= w - r && y < r) {
        cx = 2 * (w - r);
        cy = 2 * r;
    } else if (x < r && y >= h - r) {
        cx = 2 * r;
        cy = 2 * (h - r);
    } else if (x >= w - r && y >= h - r) {
        cx = 2 * (w - r);
        cy = 2 * (h - r);
    } else {
        return false;
    }
    const int dx = (2 * x + 1) - cx;
    const int dy = (2 * y + 1) - cy;
    return dx * dx + dy * dy > (2 * r) * (2 * r);
}
