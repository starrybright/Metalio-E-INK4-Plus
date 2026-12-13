// Host test: g++ -std=c++17 -I main tools/tests/test_jpeg_hw_plan.cc -o /tmp/test_jpeg_hw_plan && /tmp/test_jpeg_hw_plan
#include <cstdio>
#include <vector>
#include "infra/image/jpeg_hw_plan.h"

static int fail = 0;
#define CHECK(cond)                                    \
    do {                                               \
        if (!(cond)) {                                 \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); \
            ++fail;                                    \
        }                                              \
    } while (0)

// 組最小 JPEG 標頭：SOI + APP0 + SOF(marker) + SOS
static std::vector<uint8_t> MakeHeader(uint8_t sof_marker, int w, int h, int nf, uint8_t hivi = 0x11) {
    std::vector<uint8_t> d = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x04, 0x00, 0x00};
    const int seg = 8 + 3 * nf;
    d.push_back(0xFF);
    d.push_back(sof_marker);
    d.push_back(uint8_t(seg >> 8));
    d.push_back(uint8_t(seg));
    d.push_back(8);  // precision
    d.push_back(uint8_t(h >> 8));
    d.push_back(uint8_t(h));
    d.push_back(uint8_t(w >> 8));
    d.push_back(uint8_t(w));
    d.push_back(uint8_t(nf));
    for (int i = 0; i < nf; ++i) {
        d.push_back(uint8_t(i + 1));
        d.push_back(hivi);
        d.push_back(0);
    }
    d.push_back(0xFF);
    d.push_back(0xDA);
    return d;
}

int main() {
    JpegHwPlan plan;
    // 伺服器正規化頁：基線灰階 1368x2432
    auto gray = MakeHeader(0xC0, 1368, 2432, 1);
    CHECK(PlanJpegHwDecode(gray.data(), gray.size(), &plan));
    CHECK(plan.src_w == 1368 && plan.src_h == 2432);
    CHECK(plan.stride == 1368 && plan.rows == 2432);
    // 非 8 倍數尺寸 MCU 取整
    auto odd = MakeHeader(0xC0, 1000, 1500, 1);
    CHECK(PlanJpegHwDecode(odd.data(), odd.size(), &plan));
    CHECK(plan.stride == 1000 && plan.rows == 1504);
    // 彩色、漸進式、取樣因子非 1、超限、截斷皆回退軟體
    auto color = MakeHeader(0xC0, 1368, 2432, 3);
    CHECK(!PlanJpegHwDecode(color.data(), color.size(), &plan));
    auto prog = MakeHeader(0xC2, 1368, 2432, 1);
    CHECK(!PlanJpegHwDecode(prog.data(), prog.size(), &plan));
    auto sampled = MakeHeader(0xC0, 1368, 2432, 1, 0x21);
    CHECK(!PlanJpegHwDecode(sampled.data(), sampled.size(), &plan));
    auto huge = MakeHeader(0xC0, 4000, 4000, 1);
    CHECK(!PlanJpegHwDecode(huge.data(), huge.size(), &plan));
    CHECK(!PlanJpegHwDecode(gray.data(), 6, &plan));
    CHECK(!PlanJpegHwDecode(nullptr, 0, &plan));

    // 2x2 box 平均
    const uint8_t src[16] = {0, 10, 100, 110, 20, 30, 120, 130, 200, 210, 50, 60, 220, 230, 70, 80};
    uint8_t dst[4] = {};
    DownsampleGrayBox(src, 4, 4, 4, dst, 2, 2);
    CHECK(dst[0] == 15 && dst[1] == 115 && dst[2] == 215 && dst[3] == 65);
    // 同尺寸複製捨 padding
    const uint8_t padded[16] = {1, 2, 99, 99, 3, 4, 99, 99, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t copy[4] = {};
    DownsampleGrayBox(padded, 2, 2, 4, copy, 2, 2);
    CHECK(copy[0] == 1 && copy[1] == 2 && copy[2] == 3 && copy[3] == 4);
    // 非整數倍降採樣不越界、值域合理
    std::vector<uint8_t> big(1368 * 16, 128);
    std::vector<uint8_t> small(684 * 8, 0);
    DownsampleGrayBox(big.data(), 1368, 16, 1368, small.data(), 684, 8);
    CHECK(small[0] == 128 && small[small.size() - 1] == 128);

    std::printf("%s\n", fail ? "FAIL" : "PASS");
    return fail ? 1 : 0;
}
