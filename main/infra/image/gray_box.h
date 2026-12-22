#pragma once

// 灰階 box 平均縮放共用核心：解碼降採樣（jpeg_hw_plan）與頁面圖
// transform（book_page_image）共用同一份實作。純邏輯、主機可測
// （tools/tests/test_gray_box.cc）。
//
// 邊界語意與舊 Bresenham 迴圈逐位元相同：第 i 個輸出像素覆蓋來源
// [floor(i*src/out), floor((i+1)*src/out))，放大時 step=0 退化為
// 寬 1 的最近鄰；平均為 (sum + count/2) / count 四捨五入。
// 快路徑：1:1 複製、精確 2:1 的 2x2 特化、邊界表（免逐像素
// div/mod）、count<=16 時 ceil 倒數乘法取代除法（窮舉驗證位元
// 精確，見主機測試）、identity LUT 以 nullptr 表示跳查表。

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gray_box {

// 單軸邊界表。依幾何 (src,out) 快取於呼叫端持有物件；同一幾何
// 重複翻格／翻頁免重建。start/width 用 int16（來源邊長 <=30000
// 才建表，超過走 Bresenham 後備路徑）。
struct BoundaryTable {
    int src = 0;
    int out = 0;
    int width0 = 0;  // 表中出現的寬度至多兩種（floor/ceil 或放大時 1）
    int width1 = 0;
    std::vector<int16_t> start;
    std::vector<int16_t> width;

    bool Matches(int s, int o) const {
        return src == s && out == o && static_cast<int>(start.size()) == o;
    }
};

inline bool BuildBoundary(BoundaryTable& table, int src, int out) {
    if (src <= 0 || out <= 0 || src > 30000 || out > 30000) {
        return false;
    }
    if (table.Matches(src, out)) {
        return true;
    }
    table.src = src;
    table.out = out;
    table.start.resize(static_cast<size_t>(out));
    table.width.resize(static_cast<size_t>(out));
    int x0 = 0;
    int err = 0;
    table.width0 = 0;
    table.width1 = 0;
    for (int i = 0; i < out; ++i) {
        err += src;
        const int step = err / out;
        err %= out;
        const int w = step > 0 ? step : 1;
        table.start[static_cast<size_t>(i)] = static_cast<int16_t>(x0);
        table.width[static_cast<size_t>(i)] = static_cast<int16_t>(w);
        if (table.width0 == 0) {
            table.width0 = w;
        } else if (w != table.width0 && table.width1 == 0) {
            table.width1 = w;
        }
        x0 += step;
    }
    if (table.width1 == 0) {
        table.width1 = table.width0;
    }
    return true;
}

// ceil(2^16 / count)；count<=16 時 (n*inv)>>16 == n/count 對所有
// n <= 255*count+count/2 位元精確（主機窮舉驗證）。count>16 回 0，
// 呼叫端走一般除法。
inline uint32_t ReciprocalCeil16(uint32_t count) {
    if (count == 0 || count > 16) {
        return 0;
    }
    return (65536u + count - 1) / count;
}

inline uint32_t DivideRounded(uint32_t sum, uint32_t count, uint32_t reciprocal) {
    const uint32_t n = sum + count / 2;
    if (count == 1) {
        return n;
    }
    if (reciprocal != 0) {
        return (n * reciprocal) >> 16;
    }
    return n / count;
}

// 原地套 LUT；lut=nullptr 為 identity，直接跳過（不讀不寫）。
inline void ApplyLutInPlace(uint8_t* pixels, size_t count, const uint8_t* lut) {
    if (!pixels || !lut) {
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        pixels[i] = lut[pixels[i]];
    }
}

// L4 打包／展開（面板 16 階）：打包量化 (p*15+127)/255、展開
// gray*17，與顯示路徑 EpdL8Gray 同公式，往返顯示無損。
inline void PackL4(const uint8_t* pixels, size_t count, uint8_t* packed) {
    size_t i = 0;
    for (; i + 1 < count; i += 2) {
        const unsigned lo = (unsigned(pixels[i]) * 15 + 127) / 255;
        const unsigned hi = (unsigned(pixels[i + 1]) * 15 + 127) / 255;
        packed[i / 2] = static_cast<uint8_t>(lo | (hi << 4));
    }
    if (i < count) {
        packed[i / 2] = static_cast<uint8_t>((unsigned(pixels[i]) * 15 + 127) / 255);
    }
}

inline void UnpackL4(const uint8_t* packed, size_t count, uint8_t* pixels) {
    size_t i = 0;
    for (; i + 1 < count; i += 2) {
        const uint8_t byte = packed[i / 2];
        pixels[i] = static_cast<uint8_t>((byte & 15) * 17);
        pixels[i + 1] = static_cast<uint8_t>((byte >> 4) * 17);
    }
    if (i < count) {
        pixels[i] = static_cast<uint8_t>((packed[i / 2] & 15) * 17);
    }
}

// box 平均縮放來源矩形 (src_x,src_y,src_w,src_h) 到 dst
// (out_w x out_h，列寬 out_w)，可選 LUT（nullptr=identity）。
// cache_x/cache_y 為呼叫端持有的邊界表快取（可為 nullptr，
// 此時用區域表）；呼叫端須保證同一快取物件不被多執行緒同時用。
inline void BoxResample(const uint8_t* src, int stride, int src_x, int src_y, int src_w,
                        int src_h, uint8_t* dst, int out_w, int out_h, const uint8_t* lut,
                        BoundaryTable* cache_x, BoundaryTable* cache_y) {
    if (!src || !dst || src_w <= 0 || src_h <= 0 || out_w <= 0 || out_h <= 0) {
        return;
    }
    const uint8_t* origin = src + static_cast<size_t>(src_y) * stride + src_x;
    if (src_w == out_w && src_h == out_h) {
        for (int y = 0; y < out_h; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * out_w,
                        origin + static_cast<size_t>(y) * stride, static_cast<size_t>(out_w));
        }
        ApplyLutInPlace(dst, static_cast<size_t>(out_w) * out_h, lut);
        return;
    }
    if (src_w == 2 * out_w && src_h == 2 * out_h) {
        // 解碼降採樣主路徑（伺服器 2x -> 整頁 1x 精確 2:1）。
        for (int y = 0; y < out_h; ++y) {
            const uint8_t* row0 = origin + static_cast<size_t>(2 * y) * stride;
            const uint8_t* row1 = row0 + stride;
            uint8_t* target = dst + static_cast<size_t>(y) * out_w;
            if (lut) {
                for (int x = 0; x < out_w; ++x) {
                    const uint32_t sum = uint32_t(row0[2 * x]) + row0[2 * x + 1] + row1[2 * x] +
                                         row1[2 * x + 1];
                    target[x] = lut[(sum + 2) >> 2];
                }
            } else {
                for (int x = 0; x < out_w; ++x) {
                    const uint32_t sum = uint32_t(row0[2 * x]) + row0[2 * x + 1] + row1[2 * x] +
                                         row1[2 * x + 1];
                    target[x] = static_cast<uint8_t>((sum + 2) >> 2);
                }
            }
        }
        return;
    }
    BoundaryTable local_x;
    BoundaryTable local_y;
    BoundaryTable& table_x = cache_x ? *cache_x : local_x;
    BoundaryTable& table_y = cache_y ? *cache_y : local_y;
    if (!BuildBoundary(table_x, src_w, out_w) || !BuildBoundary(table_y, src_h, out_h)) {
        // 邊長超表上限：舊 Bresenham 迴圈後備（語意相同）。
        int y0 = 0;
        int y_err = 0;
        for (int y = 0; y < out_h; ++y) {
            y_err += src_h;
            const int y_step = y_err / out_h;
            y_err %= out_h;
            const int y1 = y_step > 0 ? y0 + y_step : y0 + 1;
            uint8_t* target = dst + static_cast<size_t>(y) * out_w;
            int x0 = 0;
            int x_err = 0;
            for (int x = 0; x < out_w; ++x) {
                x_err += src_w;
                const int x_step = x_err / out_w;
                x_err %= out_w;
                const int x1 = x_step > 0 ? x0 + x_step : x0 + 1;
                uint32_t sum = 0;
                for (int sy = y0; sy < y1; ++sy) {
                    const uint8_t* row = origin + static_cast<size_t>(sy) * stride + x0;
                    for (int sx = 0; sx < x1 - x0; ++sx) {
                        sum += row[sx];
                    }
                }
                const uint32_t count = uint32_t(x1 - x0) * uint32_t(y1 - y0);
                const uint32_t value = DivideRounded(sum, count, ReciprocalCeil16(count));
                target[x] = lut ? lut[value] : static_cast<uint8_t>(value);
                x0 += x_step;
            }
            y0 += y_step;
        }
        return;
    }
    for (int y = 0; y < out_h; ++y) {
        const int y0 = table_y.start[static_cast<size_t>(y)];
        const int rows = table_y.width[static_cast<size_t>(y)];
        const uint32_t count0 = uint32_t(table_x.width0) * uint32_t(rows);
        const uint32_t count1 = uint32_t(table_x.width1) * uint32_t(rows);
        const uint32_t recip0 = ReciprocalCeil16(count0);
        const uint32_t recip1 = ReciprocalCeil16(count1);
        uint8_t* target = dst + static_cast<size_t>(y) * out_w;
        for (int x = 0; x < out_w; ++x) {
            const int x0 = table_x.start[static_cast<size_t>(x)];
            const int cols = table_x.width[static_cast<size_t>(x)];
            uint32_t sum = 0;
            for (int sy = 0; sy < rows; ++sy) {
                const uint8_t* row = origin + static_cast<size_t>(y0 + sy) * stride + x0;
                for (int sx = 0; sx < cols; ++sx) {
                    sum += row[sx];
                }
            }
            const bool first = cols == table_x.width0;
            const uint32_t value =
                DivideRounded(sum, first ? count0 : count1, first ? recip0 : recip1);
            target[x] = lut ? lut[value] : static_cast<uint8_t>(value);
        }
    }
}

}  // namespace gray_box
