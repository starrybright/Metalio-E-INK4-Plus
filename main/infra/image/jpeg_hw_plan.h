#pragma once

#include <cstddef>
#include <cstdint>

// S31 硬體 JPEG 解碼的純邏輯：資格判定與灰階降採樣。
// 硬體限制（esp_driver_jpeg jpeg_parse_marker.c / jpeg_decode.c 查證）：
// 只支援基線 DCT（SOF0）、8-bit 精度；灰階（單分量）輸入只能輸出灰階，
// 彩色輸入不能輸出灰階；輸出尺寸向上取整到 MCU（灰階 hi=vi=1 時為 8）。
// 因此只有「基線、單分量、hi=vi=1」的頁面走硬體路徑，其餘回退軟體。

struct JpegHwPlan {
    int src_w = 0;
    int src_h = 0;
    int stride = 0;  // 硬體輸出列寬（MCU 取整後）
    int rows = 0;    // 硬體輸出列數（MCU 取整後）
};

inline int JpegHwAlign8(int v) {
    return (v + 7) & ~7;
}

// 解析 JPEG 標頭判定硬體資格；不符合或解析失敗回 false（呼叫端回退軟體）。
inline bool PlanJpegHwDecode(const uint8_t* data, size_t len, JpegHwPlan* plan) {
    if (!data || !plan || len < 4 || data[0] != 0xFF || data[1] != 0xD8) {
        return false;
    }
    size_t i = 2;
    while (i + 4 <= len) {
        if (data[i] != 0xFF) {
            return false;
        }
        const uint8_t marker = data[i + 1];
        if (marker == 0xD9 || marker == 0xDA) {  // EOI / SOS 前沒找到 SOF0
            return false;
        }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) {
            i += 2;
            continue;
        }
        const size_t seg = (size_t(data[i + 2]) << 8) | data[i + 3];
        if (seg < 2 || i + 2 + seg > len) {
            return false;
        }
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            if (marker != 0xC0) {
                return false;  // 漸進式等非基線：硬體不支援
            }
            // SOF0: Lf(2) P(1) Y(2) X(2) Nf(1) [Ci Hi|Vi Tq] * Nf
            if (seg < 8 + 3) {
                return false;
            }
            const uint8_t* p = data + i + 4;
            if (p[0] != 8) {
                return false;  // 精度非 8-bit
            }
            const int h = (int(p[1]) << 8) | p[2];
            const int w = (int(p[3]) << 8) | p[4];
            const int nf = p[5];
            if (w <= 0 || h <= 0 || nf != 1) {
                return false;  // 彩色不能輸出灰階
            }
            if (p[7] != 0x11) {
                return false;  // hi=vi=1 才有確定的 MCU 取整
            }
            if (int64_t(w) * h > 8 * 1024 * 1024) {
                return false;  // 輸出緩衝上限 8MP，超限回退軟體串流
            }
            plan->src_w = w;
            plan->src_h = h;
            plan->stride = JpegHwAlign8(w);
            plan->rows = JpegHwAlign8(h);
            return true;
        }
        i += 2 + seg;
    }
    return false;
}

// 灰階 box 平均降採樣：src（stride 列寬）-> dst（out_w x out_h）。
// 1368x2432 -> 684x1216 時每輸出像素為 2x2 平均，畫質優於 TJpgDec
// 1/2 IDCT 跳像素；同尺寸時逐列複製（只取 src_w 寬，捨 MCU padding）。
inline void DownsampleGrayBox(const uint8_t* src, int src_w, int src_h, int stride, uint8_t* dst, int out_w,
                              int out_h) {
    if (!src || !dst || src_w <= 0 || src_h <= 0 || out_w <= 0 || out_h <= 0) {
        return;
    }
    if (src_w == out_w && src_h == out_h) {
        for (int y = 0; y < out_h; ++y) {
            const uint8_t* row = src + size_t(y) * stride;
            uint8_t* target = dst + size_t(y) * out_w;
            for (int x = 0; x < out_w; ++x) {
                target[x] = row[x];
            }
        }
        return;
    }
    for (int y = 0; y < out_h; ++y) {
        const int y0 = int(int64_t(y) * src_h / out_h);
        int y1 = int(int64_t(y + 1) * src_h / out_h);
        if (y1 <= y0) {
            y1 = y0 + 1;
        }
        uint8_t* target = dst + size_t(y) * out_w;
        for (int x = 0; x < out_w; ++x) {
            const int x0 = int(int64_t(x) * src_w / out_w);
            int x1 = int(int64_t(x + 1) * src_w / out_w);
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            uint32_t sum = 0;
            for (int sy = y0; sy < y1; ++sy) {
                const uint8_t* row = src + size_t(sy) * stride;
                for (int sx = x0; sx < x1; ++sx) {
                    sum += row[sx];
                }
            }
            const uint32_t count = uint32_t(x1 - x0) * uint32_t(y1 - y0);
            target[x] = static_cast<uint8_t>((sum + count / 2) / count);
        }
    }
}
