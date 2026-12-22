#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

// 頁面圖顯示後處理的純邏輯：guided view 分段放大格線、去白邊裁切、
// 對比 LUT。只吃像素與尺寸，不碰 LVGL／檔案，供主機測試直接驗證。
// 顯示管線：原始解碼圖（快取存原圖）→ 去白邊矩形 → guided 格矩形
// → 縮放到視口 → 對比 LUT。開關切換只重跑顯示，不失效快取。

namespace page_image_view {

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool empty() const { return w <= 0 || h <= 0; }
};

struct Grid {
    int cols = 1;
    int rows = 1;
    int cells() const { return cols * rows; }
};

// 依「整頁 fit 進視口後的顯示尺寸」決定格線，目標約 2x 放大：
// 直向漫畫頁（顯示寬=視口寬、高約 0.8 視口高）→ 2x2；
// 橫向看漫畫頁（顯示寬約 0.4 視口寬、高=視口高）→ 1x2 上下半頁；
// 寬圖（顯示高小）→ 2x1；長條圖 → 1xN。至少 2 格。
inline Grid GuidedGrid(int img_w, int img_h, int view_w, int view_h) {
    Grid grid;
    if (img_w <= 0 || img_h <= 0 || view_w <= 0 || view_h <= 0) {
        return grid;
    }
    const double scale = std::min(static_cast<double>(view_w) / img_w,
                                  static_cast<double>(view_h) / img_h);
    const double disp_w = img_w * scale;
    const double disp_h = img_h * scale;
    grid.cols = std::clamp(static_cast<int>(std::lround(2.0 * disp_w / view_w)), 1, 3);
    grid.rows = std::clamp(static_cast<int>(std::lround(2.0 * disp_h / view_h)), 1, 4);
    if (grid.cells() < 2) {
        // 小圖或正方形圖：沿較長顯示邊切兩格。
        if (disp_w >= disp_h) {
            grid.cols = 2;
        } else {
            grid.rows = 2;
        }
    }
    return grid;
}

// 第 index 格在來源矩形內的範圍。格序逐列、列內依閱讀方向：
// rtl 時列內由右往左（漫畫格序），ltr 由左往右。
// 每格向外擴張 overlap 比例（相鄰格重疊，避免格線切斷對白），
// 夾在來源矩形內；擴張不改變格序中心。
inline Rect GuidedCellRect(Rect src, Grid grid, int index, bool rtl) {
    if (src.empty() || grid.cols <= 0 || grid.rows <= 0) {
        return src;
    }
    index = std::clamp(index, 0, grid.cells() - 1);
    const int row = index / grid.cols;
    const int col_in_order = index % grid.cols;
    const int col = rtl ? (grid.cols - 1 - col_in_order) : col_in_order;
    const int x0 = src.x + src.w * col / grid.cols;
    const int x1 = src.x + src.w * (col + 1) / grid.cols;
    const int y0 = src.y + src.h * row / grid.rows;
    const int y1 = src.y + src.h * (row + 1) / grid.rows;
    constexpr int kOverlapPercent = 8;  // 每邊擴張格尺寸的 8%
    const int pad_x = (x1 - x0) * kOverlapPercent / 100;
    const int pad_y = (y1 - y0) * kOverlapPercent / 100;
    Rect cell;
    cell.x = std::max(src.x, x0 - pad_x);
    cell.y = std::max(src.y, y0 - pad_y);
    cell.w = std::min(src.x + src.w, x1 + pad_x) - cell.x;
    cell.h = std::min(src.y + src.h, y1 + pad_y) - cell.y;
    return cell;
}

// 去白邊：掃四邊近白列/行，回傳墨跡包圍盒（加小 padding）。
// 防誤裁：全白頁回整頁；出血頁墨跡貼邊自然不裁；任一邊裁切
// 上限為該邊尺寸的 25%，裁後至少保留 50% 寬高，超過就回整頁
// （多半是判定失準而非真白邊）。灰霧頁背景非近白，整頁皆墨不裁。
// 列/行墨跡門檻：該列近白以外像素占比 > 0.1% 才算有內容，
// 忽略 JPEG 雜訊與孤立污點。
inline Rect TrimWhiteBorder(const uint8_t* pixels, int w, int h, int stride) {
    const Rect full{0, 0, w, h};
    if (!pixels || w <= 0 || h <= 0 || stride < w) {
        return full;
    }
    constexpr uint8_t kNearWhite = 0xF0;
    const int row_ink_min = std::max(1, w / 1000);
    const int col_ink_min = std::max(1, h / 1000);
    int top = -1;
    int bottom = -1;
    for (int y = 0; y < h; ++y) {
        const uint8_t* row = pixels + static_cast<size_t>(y) * stride;
        int ink = 0;
        for (int x = 0; x < w; ++x) {
            if (row[x] < kNearWhite && ++ink > row_ink_min) {
                break;
            }
        }
        if (ink > row_ink_min) {
            if (top < 0) {
                top = y;
            }
            bottom = y;
        }
    }
    if (top < 0) {
        return full;  // 全白頁
    }
    int left = -1;
    int right = -1;
    for (int x = 0; x < w; ++x) {
        int ink = 0;
        for (int y = top; y <= bottom; ++y) {
            if (pixels[static_cast<size_t>(y) * stride + x] < kNearWhite &&
                ++ink > col_ink_min) {
                break;
            }
        }
        if (ink > col_ink_min) {
            if (left < 0) {
                left = x;
            }
            right = x;
        }
    }
    if (left < 0) {
        return full;
    }
    // 裁切上限與最小保留，任一超限整頁不裁。
    if (left > w / 4 || (w - 1 - right) > w / 4 || top > h / 4 ||
        (h - 1 - bottom) > h / 4) {
        return full;
    }
    if (right - left + 1 < w / 2 || bottom - top + 1 < h / 2) {
        return full;
    }
    constexpr int kPad = 4;  // 留一點呼吸邊，不貼著墨跡切
    Rect out;
    out.x = std::max(0, left - kPad);
    out.y = std::max(0, top - kPad);
    out.w = std::min(w, right + 1 + kPad) - out.x;
    out.h = std::min(h, bottom + 1 + kPad) - out.y;
    return out;
}

// 對比三檔：0 原圖、1 加深、2 加淡。gamma 曲線、端點固定、單調。
// 加深 gamma 1.4（灰霧掃描件壓暗中間調）、加淡 gamma 0.65
// （網點過深時提亮）。值待實機校，先給合理預設。
inline const std::array<uint8_t, 256>& ContrastLut(int mode) {
    static const std::array<uint8_t, 256> kIdentity = [] {
        std::array<uint8_t, 256> lut{};
        for (size_t i = 0; i < lut.size(); ++i) {
            lut[i] = static_cast<uint8_t>(i);
        }
        return lut;
    }();
    static const std::array<uint8_t, 256> kDeepen = [] {
        std::array<uint8_t, 256> lut{};
        for (size_t i = 0; i < lut.size(); ++i) {
            lut[i] = static_cast<uint8_t>(
                std::lround(255.0 * std::pow(i / 255.0, 1.4)));
        }
        return lut;
    }();
    static const std::array<uint8_t, 256> kLighten = [] {
        std::array<uint8_t, 256> lut{};
        for (size_t i = 0; i < lut.size(); ++i) {
            lut[i] = static_cast<uint8_t>(
                std::lround(255.0 * std::pow(i / 255.0, 0.65)));
        }
        return lut;
    }();
    if (mode == 1) {
        return kDeepen;
    }
    if (mode == 2) {
        return kLighten;
    }
    return kIdentity;
}

// 預取准入：快取條目以 L4 打包存放（每像素半位元組），准入只須
// 預留打包後尺寸；解碼瞬時 L8 工作集由預取 scope 的 PSRAM 准入
// 另行把關。用整幀 L8 尺寸當門檻會在快取滿載邊際永久擋下預取
// （2026-12-22 跳頁後 used=5,085,072、budget=5,892,520，差額
// 807,448 < 整幀，每次切頁 current miss、預取零解碼）。
inline bool PrefetchCacheAdmission(size_t used, size_t budget, size_t frame_pixels) {
    const size_t packed = (frame_pixels + 1) / 2;
    return used <= budget && packed <= budget - used;
}

// 去白邊矩形 16 格 LRU：鍵由呼叫端組成，須含書籍身分＋href＋
// 章節（換書同 href 同尺寸不得誤命中舊矩形）；解碼尺寸另存欄位
// 比對，guided／去白邊開關改尺寸自然失效，對比切換不失效。
// 僅 UI 執行緒使用（transform 路徑），不加鎖。
struct TrimRectCache {
    static constexpr size_t kCapacity = 16;
    struct Entry {
        std::string key;
        int img_w = 0;
        int img_h = 0;
        Rect rect;
    };
    std::array<Entry, kCapacity> entries;  // [0] 最近使用
    size_t count = 0;

    bool Lookup(const std::string& key, int img_w, int img_h, Rect* rect) {
        for (size_t i = 0; i < count; ++i) {
            if (entries[i].key == key && entries[i].img_w == img_w &&
                entries[i].img_h == img_h) {
                *rect = entries[i].rect;
                Entry hit = std::move(entries[i]);
                for (size_t j = i; j > 0; --j) {
                    entries[j] = std::move(entries[j - 1]);
                }
                entries[0] = std::move(hit);
                return true;
            }
        }
        return false;
    }

    void Store(std::string key, int img_w, int img_h, Rect rect) {
        size_t slot = count < kCapacity ? count++ : kCapacity - 1;
        for (size_t i = 0; i < count; ++i) {
            if (entries[i].key == key && entries[i].img_w == img_w &&
                entries[i].img_h == img_h) {
                slot = i;
                break;
            }
        }
        for (size_t j = slot; j > 0; --j) {
            entries[j] = std::move(entries[j - 1]);
        }
        entries[0] = Entry{std::move(key), img_w, img_h, rect};
    }

    void Clear() {
        count = 0;
        for (auto& entry : entries) {
            entry.key.clear();
        }
    }
};

}  // namespace page_image_view
