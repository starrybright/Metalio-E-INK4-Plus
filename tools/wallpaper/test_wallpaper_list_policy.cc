// Host tests for wallpaper list presentation policy (loading visibility, unchanged skip).
// Build: g++ -std=c++17 -I main tools/wallpaper/test_wallpaper_list_policy.cc -o /tmp/test_wallpaper_list_policy
#include <cstdio>
#include "ui/apps/wallpaper/wallpaper_list_policy.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

int main() {
    // 冷啟動：尚無內容，載入中顯示 loading。
    Check("cold start has no content", !WallpaperListHasContent(-1, 0));
    Check("cold start shows loading", WallpaperListShowLoading(true, WallpaperListHasContent(-1, 0)));
    Check("cold start keeps no grid", !WallpaperListKeepGrid(false, false));

    // 有內容重掃：保留格狀頁，不顯示 loading。
    Check("loaded page has content", WallpaperListHasContent(0, 0));
    Check("rescan with content hides loading", !WallpaperListShowLoading(true, WallpaperListHasContent(0, 0)));
    Check("rescan with current grid keeps grid", WallpaperListKeepGrid(true, true));
    Check("content with stale grid rebuilds", !WallpaperListKeepGrid(true, false));

    // 換頁未載入：新頁無內容，顯示 loading。
    Check("unloaded page has no content", !WallpaperListHasContent(0, 1));
    Check("unloaded page shows loading", WallpaperListShowLoading(true, WallpaperListHasContent(0, 1)));

    // 未載入完成前不顯示 loading 的反例：非載入中不顯示。
    Check("not loading hides loading", !WallpaperListShowLoading(false, false));

    // 清單未變：跳過重建。
    const WallpaperListEntryKey old_entries[] = {
        {"/sdcard/metalio/e-ink/wallpaper/a.png", 1000, 100},
        {"/sdcard/metalio/e-ink/wallpaper/b.png", 2000, 200},
    };
    const WallpaperListEntryKey same_entries[] = {
        {"/sdcard/metalio/e-ink/wallpaper/a.png", 1000, 100},
        {"/sdcard/metalio/e-ink/wallpaper/b.png", 2000, 200},
    };
    Check("identical list unchanged",
          WallpaperListEntriesUnchanged(old_entries, 2, same_entries, 2));
    Check("both empty unchanged", WallpaperListEntriesUnchanged(nullptr, 0, nullptr, 0));

    // 清單增刪觸發重建。
    const WallpaperListEntryKey added_entries[] = {
        {"/sdcard/metalio/e-ink/wallpaper/a.png", 1000, 100},
        {"/sdcard/metalio/e-ink/wallpaper/b.png", 2000, 200},
        {"/sdcard/metalio/e-ink/wallpaper/c.png", 3000, 300},
    };
    Check("added entry rebuilds", !WallpaperListEntriesUnchanged(old_entries, 2, added_entries, 3));
    Check("removed entry rebuilds", !WallpaperListEntriesUnchanged(added_entries, 3, old_entries, 2));

    // 改名觸發重建。
    const WallpaperListEntryKey renamed_entries[] = {
        {"/sdcard/metalio/e-ink/wallpaper/a.png", 1000, 100},
        {"/sdcard/metalio/e-ink/wallpaper/b2.png", 2000, 200},
    };
    Check("renamed entry rebuilds", !WallpaperListEntriesUnchanged(old_entries, 2, renamed_entries, 2));

    // 大小或 mtime 改變觸發重建。
    const WallpaperListEntryKey resized_entries[] = {
        {"/sdcard/metalio/e-ink/wallpaper/a.png", 1001, 100},
        {"/sdcard/metalio/e-ink/wallpaper/b.png", 2000, 200},
    };
    Check("size change rebuilds", !WallpaperListEntriesUnchanged(old_entries, 2, resized_entries, 2));
    const WallpaperListEntryKey retimed_entries[] = {
        {"/sdcard/metalio/e-ink/wallpaper/a.png", 1000, 102},
        {"/sdcard/metalio/e-ink/wallpaper/b.png", 2000, 200},
    };
    Check("mtime change rebuilds", !WallpaperListEntriesUnchanged(old_entries, 2, retimed_entries, 2));

    // 順序改變觸發重建。
    const WallpaperListEntryKey reordered_entries[] = {
        {"/sdcard/metalio/e-ink/wallpaper/b.png", 2000, 200},
        {"/sdcard/metalio/e-ink/wallpaper/a.png", 1000, 100},
    };
    Check("reorder rebuilds", !WallpaperListEntriesUnchanged(old_entries, 2, reordered_entries, 2));

    // 空路徑防呆。
    const WallpaperListEntryKey null_path_entries[] = {
        {nullptr, 1000, 100},
        {"/sdcard/metalio/e-ink/wallpaper/b.png", 2000, 200},
    };
    Check("null path rebuilds", !WallpaperListEntriesUnchanged(old_entries, 2, null_path_entries, 2));
    Check("null arrays with count rebuild", !WallpaperListEntriesUnchanged(nullptr, 2, same_entries, 2));

    // 內圓角半徑：外半徑減邊框寬，與外框弧線同心。
    Check("grid inner radius concentric", WallpaperInnerRadius(17, 2) == 15);
    Check("preview inner radius concentric", WallpaperInnerRadius(16, 3) == 13);
    Check("zero border keeps radius", WallpaperInnerRadius(12, 0) == 12);
    Check("border equals radius clamps to zero", WallpaperInnerRadius(2, 2) == 0);
    Check("border exceeds radius clamps to zero", WallpaperInnerRadius(2, 5) == 0);
    Check("zero radius stays zero", WallpaperInnerRadius(0, 2) == 0);
    Check("negative inputs clamp to zero", WallpaperInnerRadius(-3, 2) == 0);

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
