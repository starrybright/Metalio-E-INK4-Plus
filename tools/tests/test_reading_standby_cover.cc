// Host test: g++ -std=c++17 -I main tools/tests/test_reading_standby_cover.cc -o /tmp/test_reading_standby_cover && /tmp/test_reading_standby_cover
#include <cstdio>
#include "business/reader/book_page_progress.h"
#include "business/wallpaper/reading_standby_cover.h"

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
    using Mode = ReadingStandbyCoverMode;

    // 設定值解析：缺失/非法退回預設 B，合法值原樣保留。
    Check("parse missing default B", ReadingStandbyCoverModeFromStored(-1) == Mode::CoverInfo);
    Check("parse invalid default B", ReadingStandbyCoverModeFromStored(99) == Mode::CoverInfo);
    Check("parse negative invalid", ReadingStandbyCoverModeFromStored(-42) == Mode::CoverInfo);
    Check("parse off", ReadingStandbyCoverModeFromStored(0) == Mode::Off);
    Check("parse A", ReadingStandbyCoverModeFromStored(1) == Mode::CoverOnly);
    Check("parse B", ReadingStandbyCoverModeFromStored(2) == Mode::CoverInfo);
    Check("parse C", ReadingStandbyCoverModeFromStored(3) == Mode::CoverProgress);

    // 生效判定：模式開啟＋閱讀畫面＋快取就緒，缺一退回既有待機。
    Check("use B reading ready", ReadingStandbyCoverShouldUse(Mode::CoverInfo, true, true));
    Check("use A reading ready", ReadingStandbyCoverShouldUse(Mode::CoverOnly, true, true));
    Check("use C reading ready", ReadingStandbyCoverShouldUse(Mode::CoverProgress, true, true));
    Check("off never", !ReadingStandbyCoverShouldUse(Mode::Off, true, true));
    Check("non-reading never", !ReadingStandbyCoverShouldUse(Mode::CoverInfo, false, true));
    Check("no cover fallback", !ReadingStandbyCoverShouldUse(Mode::CoverInfo, true, false));
    Check("non-reading no cover", !ReadingStandbyCoverShouldUse(Mode::CoverProgress, false, false));

    // Fit 幾何：684x1216 螢幕、3:4 封面 -> 寬滿、上下留白置中、不裁切。
    const auto fit34 = ReadingStandbyFitRect(600, 800, {0, 0, 684, 1216});
    Check("fit 3:4 w", fit34.w == 684);
    Check("fit 3:4 h", fit34.h == 912);
    Check("fit 3:4 x", fit34.x == 0);
    Check("fit 3:4 y centered", fit34.y == (1216 - 912) / 2);
    // 小封面放大到框邊。
    const auto fit_small = ReadingStandbyFitRect(320, 428, {0, 0, 684, 1216});
    Check("fit small upscale w", fit_small.w == 684);
    Check("fit small upscale h", fit_small.h == 914);
    // 寬封面（橫式）以寬為限、上下大留白。
    const auto fit_wide = ReadingStandbyFitRect(1200, 600, {0, 0, 684, 1216});
    Check("fit wide", fit_wide.w == 684 && fit_wide.h == 342 && fit_wide.y == (1216 - 342) / 2);
    // 高封面以高為限、左右留白。
    const auto fit_tall = ReadingStandbyFitRect(400, 1400, {0, 0, 684, 1216});
    Check("fit tall h", fit_tall.h == 1216);
    Check("fit tall w", fit_tall.w == 347);
    Check("fit tall x centered", fit_tall.x == (684 - 347) / 2);
    // 方形封面。
    const auto fit_sq = ReadingStandbyFitRect(800, 800, {0, 0, 684, 1216});
    Check("fit square", fit_sq.w == 684 && fit_sq.h == 684 && fit_sq.y == (1216 - 684) / 2);
    // 非法尺寸回空矩形。
    Check("fit invalid src", ReadingStandbyFitRect(0, 800, {0, 0, 684, 1216}).w == 0);
    Check("fit invalid box", ReadingStandbyFitRect(600, 800, {0, 0, 0, 1216}).h == 0);
    // 偏移框置中。
    const auto fit_off = ReadingStandbyFitRect(600, 800, {92, 72, 499, 753});
    Check("fit offset inside", fit_off.x >= 92 && fit_off.y >= 72 && fit_off.x + fit_off.w <= 92 + 499 &&
                                     fit_off.y + fit_off.h <= 72 + 753);

    // 三版面幾何。
    const auto layout_a = ReadingStandbyCoverLayout(Mode::CoverOnly, 684, 1216, 684, 912);
    Check("A cover full fit", layout_a.cover.x == 0 && layout_a.cover.w == 684 && layout_a.cover.h == 912 &&
                                  layout_a.cover.y == 152);
    Check("A no text", layout_a.text.w == 0 && layout_a.text.h == 0);
    const auto layout_b = ReadingStandbyCoverLayout(Mode::CoverInfo, 684, 1216, 684, 912);
    Check("B cover same as A", layout_b.cover.x == layout_a.cover.x && layout_b.cover.y == layout_a.cover.y &&
                                   layout_b.cover.w == layout_a.cover.w && layout_b.cover.h == layout_a.cover.h);
    Check("B no text rect", layout_b.text.w == 0);
    // B 留白區：封面上緣 152、下緣 1064，資訊卡（上卡約 y18 起、下卡貼底）落在留白或僅輕微重疊。
    Check("B top margin for card", layout_b.cover.y >= 120);
    Check("B bottom margin for card", 1216 - (layout_b.cover.y + layout_b.cover.h) >= 120);
    const auto layout_c = ReadingStandbyCoverLayout(Mode::CoverProgress, 684, 1216, 684, 912);
    Check("C cover smaller", layout_c.cover.w < 684 && layout_c.cover.h < 912);
    Check("C cover centered x", layout_c.cover.x == (684 - layout_c.cover.w) / 2);
    Check("C text below cover box", layout_c.text.y >= 72 + 753);
    Check("C text inside screen", layout_c.text.x >= 0 && layout_c.text.x + layout_c.text.w <= 684 &&
                                      layout_c.text.y + layout_c.text.h <= 1216);
    Check("C text height positive", layout_c.text.h > 100);
    // C 寬封面不溢出框。
    const auto layout_c_wide = ReadingStandbyCoverLayout(Mode::CoverProgress, 684, 1216, 1368, 684);
    Check("C wide inside", layout_c_wide.cover.w <= 499 && layout_c_wide.cover.y >= 72);
    // 非法輸入回空。
    Check("layout invalid", ReadingStandbyCoverLayout(Mode::CoverOnly, 0, 1216, 684, 912).cover.w == 0);

    // 進度夾限。
    Check("percent clamp high", ReadingStandbyClampPercentX10(1500) == 1000);
    Check("percent unknown stays", ReadingStandbyClampPercentX10(-1) == -1);
    Check("percent normal", ReadingStandbyClampPercentX10(423) == 423);

    // C 進度口徑（與底欄一致）。
    const auto cbz_mid = BookComputeStandbyProgress(true, true, 41, 100, 0, 1, 0, false, false, false);
    Check("cbz pages whole book", cbz_mid.page_current == 42 && cbz_mid.page_total == 100);
    Check("cbz percent", cbz_mid.percent_x10 == 410);
    const auto cbz_last = BookComputeStandbyProgress(true, true, 99, 100, 0, 1, 0, false, false, false);
    Check("cbz last 100", cbz_last.percent_x10 == 1000 && cbz_last.page_current == 100);
    const auto cbz_clamp = BookComputeStandbyProgress(true, true, 500, 100, 0, 1, 0, false, false, false);
    Check("cbz chapter clamp", cbz_clamp.page_current == 100 && cbz_clamp.percent_x10 == 1000);
    const auto epub = BookComputeStandbyProgress(false, false, 2, 10, 4, 20, 423, false, false, false);
    Check("epub chapter pages", epub.page_current == 5 && epub.page_total == 20);
    Check("epub percent", epub.percent_x10 == 423);
    const auto pending = BookComputeStandbyProgress(false, false, 0, 10, 0, 20, 100, true, false, false);
    Check("structure pending percent unknown", pending.percent_x10 == -1);
    const auto txt = BookComputeStandbyProgress(false, false, 0, 1, 3, 50, 60, false, true, false);
    Check("txt no toc pages unknown", !txt.pages_known && txt.percent_x10 == 60);
    const auto estimated = BookComputeStandbyProgress(false, false, 0, 10, 3, 50, 60, false, false, true);
    Check("estimated pages unknown", !estimated.pages_known);
    const auto page_images = BookComputeStandbyProgress(false, true, 7, 30, 0, 1, 233, false, false, false);
    Check("page images whole book", page_images.page_current == 8 && page_images.page_total == 30);

    // 兩層待機優先序：閱讀封面覆蓋一般待機（經典／桌布各模式），
    // 無封面／非閱讀／沿用時退回一般待機。
    using Kind = StandbyDisplayKind;
    using WpMode = WallpaperDisplayMode;
    Check("prio reading+cover A over classic",
          ResolveStandbyDisplay(Mode::CoverOnly, true, true, false, WpMode::Fullscreen) == Kind::CoverOnly);
    Check("prio reading+cover B over wallpaper info",
          ResolveStandbyDisplay(Mode::CoverInfo, true, true, true, WpMode::InfoOverlay) == Kind::CoverInfo);
    Check("prio reading+cover C over wallpaper fullscreen",
          ResolveStandbyDisplay(Mode::CoverProgress, true, true, true, WpMode::Fullscreen) == Kind::CoverProgress);
    Check("prio cover overrides transparent overlay wallpaper",
          ResolveStandbyDisplay(Mode::CoverInfo, true, true, true, WpMode::OverlayAlpha) == Kind::CoverInfo);
    Check("prio reading no cover -> wallpaper overlay",
          ResolveStandbyDisplay(Mode::CoverInfo, true, false, true, WpMode::OverlayAlpha) ==
              Kind::WallpaperOverlay);
    Check("prio reading no cover -> wallpaper info",
          ResolveStandbyDisplay(Mode::CoverOnly, true, false, true, WpMode::InfoOverlay) == Kind::WallpaperInfo);
    Check("prio reading no cover no wallpaper -> classic",
          ResolveStandbyDisplay(Mode::CoverProgress, true, false, false, WpMode::Fullscreen) == Kind::Classic);
    Check("prio non-reading -> wallpaper fullscreen",
          ResolveStandbyDisplay(Mode::CoverInfo, false, true, true, WpMode::Fullscreen) ==
              Kind::WallpaperFullscreen);
    Check("prio non-reading no wallpaper -> classic",
          ResolveStandbyDisplay(Mode::CoverInfo, false, true, false, WpMode::InfoOverlay) == Kind::Classic);
    Check("prio follow-wallpaper reading+cover -> wallpaper info",
          ResolveStandbyDisplay(Mode::Off, true, true, true, WpMode::InfoOverlay) == Kind::WallpaperInfo);
    Check("prio follow-wallpaper reading+cover no wallpaper -> classic",
          ResolveStandbyDisplay(Mode::Off, true, true, false, WpMode::Fullscreen) == Kind::Classic);
    Check("prio follow-wallpaper overlay stays overlay",
          ResolveStandbyDisplay(Mode::Off, true, true, true, WpMode::OverlayAlpha) == Kind::WallpaperOverlay);

    // B 版清單卡與桌布資訊模式共用同一開關值。
    Check("B todos shared on", ReadingStandbyCoverInfoTodosEnabled(Mode::CoverInfo, true));
    Check("B todos shared off", !ReadingStandbyCoverInfoTodosEnabled(Mode::CoverInfo, false));
    Check("A no todos", !ReadingStandbyCoverInfoTodosEnabled(Mode::CoverOnly, true));
    Check("C no todos", !ReadingStandbyCoverInfoTodosEnabled(Mode::CoverProgress, true));
    Check("off no todos", !ReadingStandbyCoverInfoTodosEnabled(Mode::Off, true));

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
