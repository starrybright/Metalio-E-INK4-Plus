// Host test: g++ -std=c++17 -I main tools/tests/test_gray_box.cc -o /tmp/test_gray_box && /tmp/test_gray_box
#include <cstdint>
#include <cstdio>
#include <vector>
#include "infra/image/gray_box.h"
#include "infra/image/jpeg_hw_plan.h"

static int g_pass = 0, g_fail = 0;
static void Check(const char* name, bool cond) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL %s\n", name);
    }
}

// 舊 Bresenham 迴圈參考實作（transform/DownsampleGrayBox 原形狀）。
static void ReferenceBox(const uint8_t* src, int stride, int src_x, int src_y, int src_w,
                         int src_h, uint8_t* dst, int out_w, int out_h, const uint8_t* lut) {
    int y0 = 0, y_err = 0;
    for (int y = 0; y < out_h; ++y) {
        y_err += src_h;
        const int y_step = y_err / out_h;
        y_err %= out_h;
        const int y1 = y_step > 0 ? y0 + y_step : y0 + 1;
        int x0 = 0, x_err = 0;
        for (int x = 0; x < out_w; ++x) {
            x_err += src_w;
            const int x_step = x_err / out_w;
            x_err %= out_w;
            const int x1 = x_step > 0 ? x0 + x_step : x0 + 1;
            uint32_t sum = 0;
            for (int sy = y0; sy < y1; ++sy) {
                const uint8_t* row = src + size_t(src_y + sy) * stride + src_x + x0;
                for (int sx = 0; sx < x1 - x0; ++sx) {
                    sum += row[sx];
                }
            }
            const uint32_t count = uint32_t(x1 - x0) * uint32_t(y1 - y0);
            const uint32_t value = (sum + count / 2) / count;
            dst[size_t(y) * out_w + x] = lut ? lut[value] : uint8_t(value);
            x0 += x_step;
        }
        y0 += y_step;
    }
}

static std::vector<uint8_t> Pattern(int w, int h, uint32_t seed) {
    std::vector<uint8_t> img(size_t(w) * h);
    uint32_t state = seed;
    for (auto& px : img) {
        state = state * 1664525u + 1013904223u;
        px = uint8_t(state >> 24);
    }
    return img;
}

int main() {
    using namespace gray_box;

    // ceil 倒數乘法位元精確：count<=16 全 sum 窮舉。
    bool recip_exact = true;
    for (uint32_t count = 1; count <= 16; ++count) {
        const uint32_t recip = ReciprocalCeil16(count);
        for (uint32_t sum = 0; sum <= 255 * count; ++sum) {
            if (DivideRounded(sum, count, recip) != (sum + count / 2) / count) {
                recip_exact = false;
            }
        }
    }
    Check("reciprocal ceil exact count<=16 exhaustive", recip_exact);
    Check("reciprocal count>16 fallback", ReciprocalCeil16(17) == 0 &&
                                              DivideRounded(1000, 17, 0) == (1000 + 8) / 17);

    // 邊界表與 Bresenham 邊界一致（窮舉小尺寸 + 真實格幾何）。
    bool bounds_ok = true;
    for (int src = 1; src <= 64 && bounds_ok; ++src) {
        for (int out = 1; out <= 64; ++out) {
            BoundaryTable table;
            if (!BuildBoundary(table, src, out)) {
                bounds_ok = false;
                break;
            }
            int x0 = 0, err = 0;
            for (int i = 0; i < out; ++i) {
                err += src;
                const int step = err / out;
                err %= out;
                const int w = step > 0 ? step : 1;
                if (table.start[size_t(i)] != x0 || table.width[size_t(i)] != w) {
                    bounds_ok = false;
                }
                x0 += step;
            }
        }
    }
    Check("boundary table exhaustive 1..64", bounds_ok);

    uint8_t lut[256];
    for (int i = 0; i < 256; ++i) {
        lut[i] = uint8_t(255 - i);
    }
    // 與參考實作逐像素等價：縮小/放大/非整數比/子矩形/stride/LUT/identity。
    struct Case {
        int src_w, src_h, out_w, out_h, src_x, src_y, stride_pad;
        bool use_lut;
    };
    const Case cases[] = {
        {1368, 1936, 684, 968, 0, 0, 0, false},   // 精確 2:1 特化
        {1368, 1936, 684, 968, 0, 0, 8, true},    // 2:1 + stride padding + LUT
        {738, 1045, 684, 968, 0, 0, 0, false},    // guided 真實格
        {738, 1045, 684, 968, 0, 0, 0, true},
        {855, 1210, 684, 968, 0, 0, 0, false},    // 去白邊 1.25x
        {684, 968, 684, 968, 0, 0, 0, true},      // 1:1 + LUT
        {100, 80, 37, 53, 0, 0, 0, false},        // 非整數縮小
        {37, 53, 100, 80, 0, 0, 0, false},        // 放大最近鄰
        {200, 300, 90, 120, 17, 29, 40, true},    // 子矩形 + padding
        {1, 1, 5, 7, 0, 0, 0, false},
        {7, 5, 1, 1, 0, 0, 0, false},
        {64, 64, 63, 63, 0, 0, 0, false},
        {63, 63, 64, 64, 0, 0, 0, false},
        {300, 200, 10, 10, 0, 0, 0, false},       // count>16 除法後備
        {1368, 16, 684, 8, 0, 0, 0, false},
    };
    bool equiv = true;
    BoundaryTable cache_x, cache_y;
    for (const auto& c : cases) {
        const int stride = c.src_x + c.src_w + c.stride_pad;
        const int img_h = c.src_y + c.src_h;
        auto img = Pattern(stride, img_h, 12345u + uint32_t(c.src_w * 7 + c.out_w));
        std::vector<uint8_t> got(size_t(c.out_w) * c.out_h, 0xAB);
        std::vector<uint8_t> want(size_t(c.out_w) * c.out_h, 0xCD);
        BoxResample(img.data(), stride, c.src_x, c.src_y, c.src_w, c.src_h, got.data(), c.out_w,
                    c.out_h, c.use_lut ? lut : nullptr, &cache_x, &cache_y);
        ReferenceBox(img.data(), stride, c.src_x, c.src_y, c.src_w, c.src_h, want.data(),
                     c.out_w, c.out_h, c.use_lut ? lut : nullptr);
        if (got != want) {
            equiv = false;
            std::printf("case %dx%d->%dx%d mismatch\n", c.src_w, c.src_h, c.out_w, c.out_h);
        }
        // 快取重用同幾何再跑一次結果不變。
        std::vector<uint8_t> again(size_t(c.out_w) * c.out_h, 0);
        BoxResample(img.data(), stride, c.src_x, c.src_y, c.src_w, c.src_h, again.data(),
                    c.out_w, c.out_h, c.use_lut ? lut : nullptr, &cache_x, &cache_y);
        if (again != want) {
            equiv = false;
        }
    }
    Check("box resample equivalent to reference", equiv);

    // identity LUT 跳查表：nullptr 不改像素；原地 LUT 正確。
    std::vector<uint8_t> px = {0, 10, 200, 255};
    ApplyLutInPlace(px.data(), px.size(), nullptr);
    Check("identity lut skip", px[1] == 10 && px[2] == 200);
    ApplyLutInPlace(px.data(), px.size(), lut);
    Check("in-place lut", px[0] == 255 && px[1] == 245 && px[3] == 0);

    // L4 pack/unpack 往返：量化階不變、奇數 count。
    bool l4_ok = true;
    for (size_t count : {size_t(1), size_t(2), size_t(3), size_t(255), size_t(4097)}) {
        auto img = Pattern(int(count), 1, 777u);
        std::vector<uint8_t> packed((count + 1) / 2, 0xEE);
        std::vector<uint8_t> back(count, 0);
        PackL4(img.data(), count, packed.data());
        UnpackL4(packed.data(), count, back.data());
        for (size_t i = 0; i < count; ++i) {
            const unsigned gray = (unsigned(img[i]) * 15 + 127) / 255;
            if (back[i] != uint8_t(gray * 17)) {
                l4_ok = false;
            }
            // 再打包階不變（顯示無損）。
            std::vector<uint8_t> repacked((count + 1) / 2, 0);
            PackL4(back.data(), count, repacked.data());
            if (repacked != packed) {
                l4_ok = false;
            }
        }
    }
    Check("L4 pack/unpack roundtrip", l4_ok);

    // DownsampleGrayBox 共用核心後語意不變。
    const uint8_t src[16] = {0, 10, 100, 110, 20, 30, 120, 130,
                             200, 210, 50, 60, 220, 230, 70, 80};
    uint8_t dst[4] = {};
    DownsampleGrayBox(src, 4, 4, 4, dst, 2, 2);
    Check("downsample 2x2", dst[0] == 15 && dst[1] == 115 && dst[2] == 215 && dst[3] == 65);

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
