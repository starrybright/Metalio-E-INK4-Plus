#pragma once
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include "config.h"

struct EpdChangeAnalysis {
    int changed;              // 变化像素数
    bool binary;              // 前后帧均为黑白，供动画路径判断
    bool writes_gray;         // 至少一个变化像素的目标值为中间灰阶
    // 变化像素的物理坐标包围盒（含端点，x 以字节对齐、至多外扩 1px）；
    // 无变化时 min > max。供状态列局部更新判定使用。
    int min_x, min_y, max_x, max_y;
};
static inline __attribute__((always_inline)) uint32_t EpdNonzeroNibbles(uint32_t value) {
    return (value | (value >> 1) | (value >> 2) | (value >> 3)) & 0x11111111u;
}
static inline __attribute__((always_inline)) uint32_t EpdGrayNibbles(uint32_t value) {
    return ((value ^ (value >> 1)) | (value ^ (value >> 2)) | (value ^ (value >> 3))) & 0x11111111u;
}
static inline __attribute__((always_inline)) uint64_t EpdNonzeroNibbles64(uint64_t value) {
    return (value | (value >> 1) | (value >> 2) | (value >> 3)) & 0x1111111111111111ull;
}
static inline __attribute__((always_inline)) uint64_t EpdGrayNibbles64(uint64_t value) {
    return ((value ^ (value >> 1)) | (value ^ (value >> 2)) | (value ^ (value >> 3))) & 0x1111111111111111ull;
}
// 每四字节包含八个像素，每个变化的半字节只计数一次。
// 尚未确定灰度状态时，相同的数据字仍需检查是否含灰度。
// width/height 为面板物理像素尺寸，行宽 width/2 字节。
[[maybe_unused]] static __attribute__((noinline, optimize("O3"))) EpdChangeAnalysis
EpdAnalyzeChanges(const uint8_t* old, const uint8_t* target, int width, int height) {
    EpdChangeAnalysis result{0, true, false, width, height, -1, -1};
    const int row_bytes = width / 2;
    const bool aligned = row_bytes % 4 == 0 &&
                         ((reinterpret_cast<uintptr_t>(old) | reinterpret_cast<uintptr_t>(target)) & 3) == 0;
    const bool aligned64 = row_bytes % 8 == 0 &&
                           ((reinterpret_cast<uintptr_t>(old) | reinterpret_cast<uintptr_t>(target)) & 7) == 0;
    typedef uint32_t AliasWord __attribute__((may_alias));
    typedef uint64_t AliasWord64 __attribute__((may_alias));
    for (int y = 0; y < height; ++y) {
        const uint8_t* old_row = old + static_cast<size_t>(y) * row_bytes;
        const uint8_t* target_row = target + static_cast<size_t>(y) * row_bytes;
        int x_byte = 0;
        if (aligned64) {
            const auto* a = reinterpret_cast<const AliasWord64*>(old_row);
            const auto* b = reinterpret_cast<const AliasWord64*>(target_row);
            for (; x_byte + 8 <= row_bytes; x_byte += 8) {
                const uint64_t av = a[x_byte / 8], bv = b[x_byte / 8], delta = av ^ bv;
                if (!delta && (!result.binary || av == 0 || av == ~0ull)) {
                    continue;
                }
                const uint64_t changed = EpdNonzeroNibbles64(delta);
                result.changed += static_cast<int>((changed * 0x1111111111111111ull) >> 60);
                if (result.binary || !result.writes_gray) {
                    const uint64_t target_gray = EpdGrayNibbles64(bv);
                    result.binary = result.binary && (target_gray | EpdGrayNibbles64(av)) == 0;
                    result.writes_gray |= (target_gray & changed) != 0;
                }
                if (delta) {
                    int first = x_byte, last = x_byte + 7;
                    while (!((delta >> (8 * (first - x_byte))) & 0xffull)) {
                        ++first;
                    }
                    while (!((delta >> (8 * (last - x_byte))) & 0xffull)) {
                        --last;
                    }
                    if (first * 2 < result.min_x) {
                        result.min_x = first * 2;
                    }
                    if (last * 2 + 1 > result.max_x) {
                        result.max_x = last * 2 + 1;
                    }
                    if (y < result.min_y) {
                        result.min_y = y;
                    }
                    result.max_y = y;
                }
            }
        } else if (aligned) {
            const auto* a = reinterpret_cast<const AliasWord*>(old_row);
            const auto* b = reinterpret_cast<const AliasWord*>(target_row);
            for (; x_byte + 4 <= row_bytes; x_byte += 4) {
                const uint32_t av = a[x_byte / 4], bv = b[x_byte / 4], delta = av ^ bv;
                if (!delta && (!result.binary || av == 0 || av == 0xffffffffu)) {
                    continue;
                }
                const uint32_t changed = EpdNonzeroNibbles(delta);
                result.changed += (changed * 0x11111111u) >> 28;
                if (result.binary || !result.writes_gray) {
                    const uint32_t target_gray = EpdGrayNibbles(bv);
                    result.binary = result.binary && (target_gray | EpdGrayNibbles(av)) == 0;
                    result.writes_gray |= (target_gray & changed) != 0;
                }
                if (delta) {
                    // 包围盒以字节为粒度：首/末变化字节各含 2px。
                    int first = x_byte, last = x_byte + 3;
                    while (!((delta >> (8 * (first - x_byte))) & 0xffu)) {
                        ++first;
                    }
                    while (!((delta >> (8 * (last - x_byte))) & 0xffu)) {
                        --last;
                    }
                    if (first * 2 < result.min_x) {
                        result.min_x = first * 2;
                    }
                    if (last * 2 + 1 > result.max_x) {
                        result.max_x = last * 2 + 1;
                    }
                    if (y < result.min_y) {
                        result.min_y = y;
                    }
                    result.max_y = y;
                }
            }
        }
        // 未对齐输入及行尾不足四字节的数据按相同规则逐字节处理。
        for (; x_byte < row_bytes; ++x_byte) {
            const unsigned av = old_row[x_byte], bv = target_row[x_byte], delta = av ^ bv;
            const uint32_t changed = EpdNonzeroNibbles(delta);
            result.changed += bool(delta & 15) + bool(delta & 240);
            if (result.binary || !result.writes_gray) {
                const uint32_t target_gray = EpdGrayNibbles(bv);
                result.binary = result.binary && (target_gray | EpdGrayNibbles(av)) == 0;
                result.writes_gray |= (target_gray & changed) != 0;
            }
            if (delta) {
                if (x_byte * 2 < result.min_x) {
                    result.min_x = x_byte * 2;
                }
                if (x_byte * 2 + 1 > result.max_x) {
                    result.max_x = x_byte * 2 + 1;
                }
                if (y < result.min_y) {
                    result.min_y = y;
                }
                result.max_y = y;
            }
        }
    }
    return result;
}

// 頂部狀態列（含其下方人員條）佔邏輯高度的條寬，以 397 參考高 800px 的
// 96px 為基準按內容高縮放（同 UiSy 比例）：397 為 96px、470 為 144px。
// 397 狀態列約 48px＋人員條 40px＝88px；470 狀態列約 64-72px＋人員條
// 61px＝125-133px，皆在條寬內並留邊距吸收面板 inset 與 UI 平移（±20px
// 平移超出時判定自然落回整頁推黑，屬安全方向）。取偶數配合位元組粒度包圍盒。
static inline int EpdTopStripPx(int content_h) {
    return ((content_h * 96 + 400) / 800) & ~1;
}

// 變化是否全落在邏輯頂部條（狀態列＋人員條）內。orient 與
// display_orient.h 一致：0 竖屏、1 左横、2 右横、3 倒置竖屏；
// 邏輯頂邊在物理面板上依序對應左、上下、右四邊。
static inline bool EpdChangesWithinTopStrip(const EpdChangeAnalysis& analysis, int panel_w, int panel_h, int orient,
                                            int strip_px) {
    if (analysis.changed <= 0 || strip_px <= 0) {
        return false;
    }
    switch (orient) {
        case 1:  // 左横：邏輯頂邊為物理上邊
            return analysis.max_y < strip_px;
        case 2:  // 右横：邏輯頂邊為物理下邊
            return analysis.min_y >= panel_h - strip_px;
        case 3:  // 倒置竖屏：邏輯頂邊為物理右邊
            return analysis.min_x >= panel_w - strip_px;
        default:  // 竖屏：邏輯頂邊為物理左邊
            return analysis.max_x < strip_px;
    }
}

// 推白只反转分带顺序，不旋转目标像素；方向值与 display_orient.h 一致。
static inline int EpdWipeOrient(int orient, int direction) {
    return direction > 0 ? (orient ^ 3) : orient;
}

// 以下函数仅准备像素数据，波形选择和扫描调度由调用方处理。
static inline __attribute__((always_inline)) uint8_t EpdRevealPixel(unsigned old, unsigned target, int band) {
    return ((old == 15 && target == 15 ? 15 : band) << 4) | (old == 15 ? 1 : 0) | (target == 0 ? 2 : 0);
}
// 分带循环复用同一像素内核，避免优化器在多个方向路径重复展开。
[[maybe_unused]] static __attribute__((noinline, optimize("Os"))) void EpdRevealSpan(
    uint8_t* out, const uint8_t* old, const uint8_t* target, int first, int end, int band) {
    if (first >= end) {
        return;
    }
    if (first & 1) {
        out[first] = EpdRevealPixel(old[first / 2] >> 4, target[first / 2] >> 4, band);
        ++first;
    }
    for (; first + 1 < end; first += 2) {
        const unsigned a = old[first / 2], b = target[first / 2];
        out[first] = EpdRevealPixel(a & 15, b & 15, band);
        out[first + 1] = EpdRevealPixel(a >> 4, b >> 4, band);
    }
    if (first < end) {
        out[first] = EpdRevealPixel(old[first / 2] & 15, target[first / 2] & 15, band);
    }
}
[[maybe_unused]] static __attribute__((noinline, optimize("Os"))) void EpdPackBinaryReveal(
    uint8_t* out, const uint8_t* old, const uint8_t* target, int width, int height, int orient) {
    for (int y = 0; y < height; ++y) {
        auto* dst = out + y * width;
        const auto* a = old + y * (width / 2);
        const auto* b = target + y * (width / 2);
        if (orient == 1 || orient == 2) {
            for (int band = 0; band < 10; ++band) {
                const int lo = (band * width + 9) / 10, hi = ((band + 1) * width + 9) / 10;
                EpdRevealSpan(dst, a, b, orient == 1 ? lo : width - hi, orient == 1 ? hi : width - lo, band);
            }
        } else {
            const int band = (orient == 3 ? y : height - 1 - y) * 10 / height;
            EpdRevealSpan(dst, a, b, 0, width, band);
        }
    }
}
[[maybe_unused]] static __attribute__((noinline, optimize("O3"))) void EpdPackDifference(uint8_t* out,
                                                                                         const uint8_t* old,
                                                                                         const uint8_t* target,
                                                                                         size_t bytes) {
    for (size_t i = 0; i < bytes; ++i) {
        const unsigned a = old[i], b = target[i];
        out[2 * i] = ((b & 15) << 4) | (a & 15);
        out[2 * i + 1] = (b & 240) | (a >> 4);
    }
}

static_assert(BOARD_DISPLAY_GRAY_GAMMA > 0);
inline constexpr auto kEpdOutputL8 = [] {
    std::array<uint8_t, 256> table{};
    for (size_t i = 0; i < table.size(); ++i) {
        table[i] = static_cast<uint8_t>(std::pow(i / 255.0, BOARD_DISPLAY_GRAY_GAMMA) * 255.0 + 0.5);
    }
    return table;
}();

static inline __attribute__((always_inline)) unsigned EpdL8Gray(uint8_t pixel, unsigned opacity = 255,
                                                               unsigned background = 0) {
    unsigned value = kEpdOutputL8[pixel];
    // 透明壁纸的底图已是校正后的 4 位面板灰度，只对新像素应用输出曲线。
    if (opacity != 255) {
        value = (value * opacity + background * 17 * (255 - opacity) + 127) / 255;
    }
    return (value * 15 + 127) / 255;
}

// 通用回退共用像素内核，常用横竖屏路径保留成对写入。
[[maybe_unused]] static __attribute__((noinline, noclone, optimize("Os"))) void EpdBlitScalar(
    uint8_t* fb, const uint8_t* pixels, int stride, int origin_x, int origin_y, int x1, int y1, int x2, int y2,
    int panel_w, int panel_h, int base_px, int base_py, int dx_px, int dx_py, int dy_px, int dy_py, bool binary) {
    for (int ty = y1; ty <= y2; ty += 16) {
        for (int tx = x1; tx <= x2; tx += 16) {
            const int ey = ty + 15 < y2 ? ty + 15 : y2, ex = tx + 15 < x2 ? tx + 15 : x2;
            for (int y = ty; y <= ey; ++y) {
                const auto* row = pixels + size_t(y - origin_y) * stride;
                int px = base_px + (tx - x1) * dx_px + (y - y1) * dy_px;
                int py = base_py + (tx - x1) * dx_py + (y - y1) * dy_py;
                for (int x = tx; x <= ex; ++x, px += dx_px, py += dx_py) {
                    if (unsigned(px) >= unsigned(panel_w) || unsigned(py) >= unsigned(panel_h)) {
                        continue;
                    }
                    const int offset = x - origin_x;
                    const unsigned gray = binary ? ((row[offset >> 3] >> (7 - (offset & 7))) & 1) * 15u
                                                 : EpdL8Gray(row[offset]);
                    auto& dst = fb[size_t(py) * (panel_w / 2) + px / 2];
                    const unsigned shift = (px & 1) * 4;
                    dst = (dst & ~(15u << shift)) | (gray << shift);
                }
            }
        }
    }
}

// 沿面板 X 轴成对量化并写满一个字节；奇数边缘保留相邻半字节。
[[maybe_unused]] static __attribute__((noinline, optimize("O3"))) void EpdBlitL8(
    uint8_t* fb, const uint8_t* pixels, int stride, int origin_x, int origin_y, int x1, int y1, int x2, int y2,
    int panel_w, int panel_h, int base_px, int base_py, int dx_px, int dx_py, int dy_px, int dy_py) {
    const bool portrait = dx_px == 0 && dy_py == 0 && (dx_py == 1 || dx_py == -1) && (dy_px == 1 || dy_px == -1);
    const bool landscape = dx_py == 0 && dy_px == 0 && (dx_px == 1 || dx_px == -1) && (dy_py == 1 || dy_py == -1);
    if ((panel_w & 1) || (!portrait && !landscape)) {
        EpdBlitScalar(fb, pixels, stride, origin_x, origin_y, x1, y1, x2, y2, panel_w, panel_h, base_px, base_py,
                      dx_px, dx_py, dy_px, dy_py, false);
        return;
    }
    for (int ty = y1; ty <= y2; ty += 16) {
        for (int tx = x1; tx <= x2; tx += 16) {
            const int ey = ty + 15 < y2 ? ty + 15 : y2, ex = tx + 15 < x2 ? tx + 15 : x2;
            if (portrait) {
                for (int y = ty; y <= ey;) {
                    const int px = base_px + (y - y1) * dy_px;
                    if (unsigned(px) >= unsigned(panel_w)) {
                        ++y;
                        continue;
                    }
                    const int neighbour = px + dy_px;
                    const bool pair = y < ey && (px & 1) == (dy_px < 0) && unsigned(neighbour) < unsigned(panel_w);
                    const auto* row = pixels + size_t(y - origin_y) * stride;
                    const auto* next = pair ? row + stride : row;
                    const int offset = (pair && neighbour < px ? neighbour : px) / 2;
                    int py = base_py + (tx - x1) * dx_py;
                    for (int x = tx; x <= ex; ++x, py += dx_py) {
                        if (unsigned(py) >= unsigned(panel_h)) {
                            continue;
                        }
                        const unsigned first = EpdL8Gray(row[x - origin_x]);
                        auto& dst = fb[size_t(py) * (panel_w / 2) + offset];
                        if (pair) {
                            const unsigned second = EpdL8Gray(next[x - origin_x]);
                            dst = dy_px > 0 ? first | (second << 4) : second | (first << 4);
                        } else {
                            const unsigned shift = (px & 1) * 4;
                            dst = (dst & ~(15u << shift)) | (first << shift);
                        }
                    }
                    y += pair ? 2 : 1;
                }
            } else {
                for (int y = ty; y <= ey; ++y) {
                    const auto* row = pixels + size_t(y - origin_y) * stride;
                    const int py = base_py + (y - y1) * dy_py;
                    if (unsigned(py) >= unsigned(panel_h)) {
                        continue;
                    }
                    int px = base_px + (tx - x1) * dx_px;
                    for (int x = tx; x <= ex;) {
                        if (unsigned(px) >= unsigned(panel_w)) {
                            ++x;
                            px += dx_px;
                            continue;
                        }
                        const int neighbour = px + dx_px;
                        const bool pair = x < ex && (px & 1) == (dx_px < 0) && unsigned(neighbour) < unsigned(panel_w);
                        const unsigned first = EpdL8Gray(row[x - origin_x]);
                        const int offset = (pair && neighbour < px ? neighbour : px) / 2;
                        auto& dst = fb[size_t(py) * (panel_w / 2) + offset];
                        if (pair) {
                            const unsigned second = EpdL8Gray(row[x + 1 - origin_x]);
                            dst = dx_px > 0 ? first | (second << 4) : second | (first << 4);
                        } else {
                            const unsigned shift = (px & 1) * 4;
                            dst = (dst & ~(15u << shift)) | (first << shift);
                        }
                        const int step = pair ? 2 : 1;
                        x += step;
                        px += step * dx_px;
                    }
                }
            }
        }
    }
}

static inline __attribute__((always_inline)) unsigned EpdI1White(const uint8_t* row, int bit) {
    return (row[bit >> 3] >> (7 - (bit & 7))) & 1;
}
static inline __attribute__((always_inline)) void EpdWriteBinaryPixel(uint8_t* fb, int px, int py, int panel_w,
                                                                      int panel_h, unsigned white) {
    if (unsigned(px) >= unsigned(panel_w) || unsigned(py) >= unsigned(panel_h)) {
        return;
    }
    auto& dst = fb[py * (panel_w / 2) + px / 2];
    const unsigned shift = (px & 1) * 4, mask = 15u << shift;
    dst = (dst & ~mask) | ((0u - white) & mask);
}
// 沿映射到面板 X 轴的逻辑方向成对写入，完整字节无需先读取 PSRAM。
// 奇数边缘和裁剪边界保留相邻半字节。
[[maybe_unused]] static __attribute__((noinline, optimize("O3"))) void EpdBlitI1(
    uint8_t* fb, const uint8_t* bits, int stride, int origin_x, int origin_y, int x1, int y1, int x2, int y2,
    int panel_w, int panel_h, int base_px, int base_py, int dx_px, int dx_py, int dy_px, int dy_py) {
    const bool portrait = dx_px == 0 && dy_py == 0 && (dx_py == 1 || dx_py == -1) && (dy_px == 1 || dy_px == -1);
    const bool landscape = dx_py == 0 && dy_px == 0 && (dx_px == 1 || dx_px == -1) && (dy_py == 1 || dy_py == -1);
    // 小面积横屏脏区沿用逐像素路径。
    if ((!portrait && !landscape) || (landscape && int64_t(x2 - x1 + 1) * (y2 - y1 + 1) <= 4096)) {
        EpdBlitScalar(fb, bits, stride, origin_x, origin_y, x1, y1, x2, y2, panel_w, panel_h, base_px, base_py, dx_px,
                      dx_py, dy_px, dy_py, true);
        return;
    }
    for (int ty = y1; ty <= y2; ty += 16) {
        for (int tx = x1; tx <= x2; tx += 16) {
            const int ey = ty + 15 < y2 ? ty + 15 : y2, ex = tx + 15 < x2 ? tx + 15 : x2;
            if (portrait) {
                for (int y = ty; y <= ey;) {
                    const int px = base_px + (y - y1) * dy_px;
                    const int neighbour = px + dy_px;
                    const bool pair = y < ey && (px & 1) == (dy_px < 0) && unsigned(px) < unsigned(panel_w) &&
                                      unsigned(neighbour) < unsigned(panel_w);
                    const auto* row = bits + size_t(y - origin_y) * stride;
                    const auto* next = pair ? row + stride : row;
                    const int offset = pair ? (px < neighbour ? px : neighbour) / 2 : px / 2;
                    int py = base_py + (tx - x1) * dx_py;
                    for (int x = tx; x <= ex; ++x, py += dx_py) {
                        const unsigned first = EpdI1White(row, x - origin_x);
                        if (pair) {
                            if (unsigned(py) >= unsigned(panel_h)) {
                                continue;
                            }
                            const unsigned second = EpdI1White(next, x - origin_x);
                            fb[py * (panel_w / 2) + offset] =
                                dy_px > 0 ? first * 15 + second * 240 : first * 240 + second * 15;
                        } else {
                            EpdWriteBinaryPixel(fb, px, py, panel_w, panel_h, first);
                        }
                    }
                    y += pair ? 2 : 1;
                }
            } else {
                for (int y = ty; y <= ey; ++y) {
                    const auto* row = bits + size_t(y - origin_y) * stride;
                    const int py = base_py + (y - y1) * dy_py;
                    if (unsigned(py) >= unsigned(panel_h)) {
                        continue;
                    }
                    int px = base_px + (tx - x1) * dx_px;
                    for (int x = tx; x <= ex;) {
                        const int neighbour = px + dx_px;
                        const bool pair = x < ex && (px & 1) == (dx_px < 0) && unsigned(px) < unsigned(panel_w) &&
                                          unsigned(neighbour) < unsigned(panel_w);
                        const unsigned first = EpdI1White(row, x - origin_x);
                        if (pair) {
                            const unsigned second = EpdI1White(row, x + 1 - origin_x);
                            const int offset = (px < neighbour ? px : neighbour) / 2;
                            fb[py * (panel_w / 2) + offset] =
                                dx_px > 0 ? first * 15 + second * 240 : first * 240 + second * 15;
                        } else {
                            EpdWriteBinaryPixel(fb, px, py, panel_w, panel_h, first);
                        }
                        const int step = pair ? 2 : 1;
                        x += step;
                        px += step * dx_px;
                    }
                }
            }
        }
    }
}
