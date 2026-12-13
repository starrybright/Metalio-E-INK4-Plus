// Host test: g++ -std=c++17 -I main tools/tests/test_wallpaper_selection_guard.cc -o /tmp/test_wallpaper_selection_guard && /tmp/test_wallpaper_selection_guard
#include <cstdio>
#include "business/wallpaper/reading_standby_cover.h"
#include "business/wallpaper/wallpaper_selection_guard.h"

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
    using Hydrate = WallpaperHydrateAction;
    using Mirror = WallpaperMirrorNameAction;

    // hydrate：檔案暫時不可用絕不永久清除選擇（2026-12-13 實機 bug）。
    Check("hydrate ok use", WallpaperHydrateDecide(true, true, true, false) == Hydrate::UseSelection);
    Check("hydrate file missing keep", WallpaperHydrateDecide(true, true, false, false) == Hydrate::KeepSelection);
    Check("hydrate invalid name keep", WallpaperHydrateDecide(true, false, false, false) == Hydrate::KeepSelection);
    Check("hydrate no selection keep", WallpaperHydrateDecide(false, false, false, false) == Hydrate::KeepSelection);
    Check("hydrate explicit clear", WallpaperHydrateDecide(true, true, true, true) == Hydrate::ClearSelection);
    Check("hydrate explicit clear missing file",
          WallpaperHydrateDecide(true, true, false, true) == Hydrate::ClearSelection);

    // 鏡像檔名：空 JSON 不覆寫非空 NVS；JSON 有檔名匯入還原；缺鍵保留。
    Check("mirror json name import", WallpaperMirrorNameDecide(true, false, true) == Mirror::ImportJson);
    Check("mirror json name over nvs import", WallpaperMirrorNameDecide(true, false, false) == Mirror::ImportJson);
    Check("mirror empty json keep nvs", WallpaperMirrorNameDecide(true, true, false) == Mirror::KeepNvsBackfill);
    Check("mirror missing json keep nvs", WallpaperMirrorNameDecide(false, true, false) == Mirror::KeepNvsBackfill);
    Check("mirror both empty none", WallpaperMirrorNameDecide(true, true, true) == Mirror::NoSelection);
    Check("mirror missing both none", WallpaperMirrorNameDecide(false, true, true) == Mirror::NoSelection);

    // fresh 同步匯出：dirty 待寫變更必須匯出，不得被舊 JSON 匯入洗掉。
    Check("export dirty", WallpaperMirrorShouldExport(false, false, false, false, true));
    Check("export missing key", WallpaperMirrorShouldExport(false, false, true, false, false));
    Check("export created", WallpaperMirrorShouldExport(true, false, false, false, false));
    Check("export restoring", WallpaperMirrorShouldExport(false, true, false, false, false));
    Check("export seed", WallpaperMirrorShouldExport(false, false, false, true, false));
    Check("no export clean", !WallpaperMirrorShouldExport(false, false, false, false, false));

    // 切換封面四模式不動桌布選擇/模式：非閱讀或無封面時，
    // 任一封面模式下一般待機判定恆為原桌布資訊卡。
    using Mode = ReadingStandbyCoverMode;
    for (const Mode mode : {Mode::Off, Mode::CoverOnly, Mode::CoverInfo, Mode::CoverProgress}) {
        Check("cover switch non-reading keeps wallpaper info",
              ResolveStandbyDisplay(mode, false, true, true, WallpaperDisplayMode::InfoOverlay) ==
                  StandbyDisplayKind::WallpaperInfo);
        Check("cover switch no-cover keeps wallpaper info",
              ResolveStandbyDisplay(mode, true, false, true, WallpaperDisplayMode::InfoOverlay) ==
                  StandbyDisplayKind::WallpaperInfo);
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
