// Host test: g++ -std=c++17 -I main tools/tests/test_page_image_view.cc -o /tmp/test_page_image_view && /tmp/test_page_image_view
#include <cstdio>
#include <vector>
#include "business/reader/page_image_view.h"

static int g_pass = 0, g_fail = 0;
static void Check(const char* name, bool cond) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL %s\n", name);
    }
}

int main() {
    using namespace page_image_view;
    // Guided grid: portrait viewport 684x1216.
    auto manga = GuidedGrid(1368, 1936, 684, 1216);
    Check("manga portrait 2x2", manga.cols == 2 && manga.rows == 2);
    auto manga_land = GuidedGrid(1368, 1936, 1216, 684);
    Check("manga landscape 1x2", manga_land.cols == 1 && manga_land.rows == 2);
    auto wide = GuidedGrid(1920, 1080, 684, 1216);
    Check("wide 2x1", wide.cols == 2 && wide.rows == 1);
    auto strip = GuidedGrid(800, 3200, 684, 1216);
    Check("strip 1xN", strip.cols == 1 && strip.rows >= 2);
    auto square = GuidedGrid(1000, 1000, 684, 1216);
    Check("square >=2 cells", square.cells() >= 2);
    Check("bad dims 1x1", GuidedGrid(0, 0, 684, 1216).cells() == 1);

    // Cell order: rtl first cell is top-right, ltr top-left.
    Rect page{0, 0, 1368, 1936};
    Rect rtl0 = GuidedCellRect(page, manga, 0, true);
    Rect rtl1 = GuidedCellRect(page, manga, 1, true);
    Rect rtl2 = GuidedCellRect(page, manga, 2, true);
    Rect rtl3 = GuidedCellRect(page, manga, 3, true);
    Check("rtl cell0 top-right", rtl0.x > page.w / 3 && rtl0.y == 0);
    Check("rtl cell1 top-left", rtl1.x == 0 && rtl1.y == 0);
    Check("rtl cell2 bottom-right", rtl2.x > page.w / 3 && rtl2.y > page.h / 3);
    Check("rtl cell3 bottom-left", rtl3.x == 0 && rtl3.y > page.h / 3);
    Rect ltr0 = GuidedCellRect(page, manga, 0, false);
    Rect ltr1 = GuidedCellRect(page, manga, 1, false);
    Check("ltr cell0 top-left", ltr0.x == 0 && ltr0.y == 0);
    Check("ltr cell1 top-right", ltr1.x > page.w / 3 && ltr1.y == 0);
    // Overlap: adjacent cells overlap, all inside page.
    Check("cells overlap", rtl1.x + rtl1.w > rtl0.x);
    Check("cells inside", rtl3.x + rtl3.w <= page.w && rtl3.y + rtl3.h <= page.h);
    Check("index clamped", GuidedCellRect(page, manga, 99, true).x == rtl3.x);

    // Trim: 8% white border around ink box.
    const int W = 1000, H = 1400;
    std::vector<uint8_t> img(W * H, 255);
    for (int y = 112; y < H - 112; ++y) {
        for (int x = 80; x < W - 80; ++x) {
            img[y * W + x] = 0;
        }
    }
    Rect trim = TrimWhiteBorder(img.data(), W, H, W);
    Check("trim finds border", trim.x >= 70 && trim.x <= 80 && trim.y >= 100 &&
                                   trim.y <= 112 && trim.w < W && trim.h < H);
    // All white: no trim.
    std::vector<uint8_t> white(W * H, 255);
    Rect tw = TrimWhiteBorder(white.data(), W, H, W);
    Check("all white no trim", tw.w == W && tw.h == H);
    // Bleed: ink to edges, no trim.
    std::vector<uint8_t> bleed(W * H, 0);
    Rect tb = TrimWhiteBorder(bleed.data(), W, H, W);
    Check("bleed no trim", tb.w == W && tb.h == H);
    // Gray fog: background 200 (not near-white), no trim.
    std::vector<uint8_t> fog(W * H, 200);
    Rect tf = TrimWhiteBorder(fog.data(), W, H, W);
    Check("fog no trim", tf.w == W && tf.h == H);
    // Tiny ink island in middle: exceeds caps, no trim.
    std::vector<uint8_t> island(W * H, 255);
    for (int y = 650; y < 750; ++y) {
        for (int x = 450; x < 550; ++x) {
            island[y * W + x] = 0;
        }
    }
    Rect ti = TrimWhiteBorder(island.data(), W, H, W);
    Check("island no trim", ti.w == W && ti.h == H);
    // Specks in border ignored.
    img[10 * W + 10] = 0;
    img[20 * W + 500] = 0;
    Rect ts = TrimWhiteBorder(img.data(), W, H, W);
    Check("specks ignored", ts.y >= 100);

    // Contrast LUTs: endpoints, monotonic, direction.
    for (int mode = 0; mode < 3; ++mode) {
        const auto& lut = ContrastLut(mode);
        bool mono = lut[0] == 0 && lut[255] == 255;
        for (int i = 1; i < 256; ++i) {
            mono = mono && lut[i] >= lut[i - 1];
        }
        Check(mode == 0 ? "lut identity mono" : mode == 1 ? "lut deepen mono" : "lut lighten mono",
              mono);
    }
    Check("identity exact", ContrastLut(0)[128] == 128);
    Check("deepen darkens mid", ContrastLut(1)[128] < 128);
    Check("lighten brightens mid", ContrastLut(2)[128] > 128);
    Check("bad mode identity", ContrastLut(9)[128] == 128);

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
