// Host tests for wallpaper display-mode migration (89.12 info overlay).
// Build: g++ -std=c++17 -I main tools/wallpaper/test_wallpaper_mode.cc -o /tmp/test_wallpaper_mode
#include <cstdio>
#include <initializer_list>
#include "business/wallpaper/wallpaper_mode.h"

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
    using M = WallpaperDisplayMode;

    // New key present: stored enum wins over legacy bool.
    Check("stored fullscreen", WallpaperModeFromStored(0, true) == M::Fullscreen);
    Check("stored overlay", WallpaperModeFromStored(1, false) == M::OverlayAlpha);
    Check("stored info", WallpaperModeFromStored(2, false) == M::InfoOverlay);
    Check("stored info beats legacy true", WallpaperModeFromStored(2, true) == M::InfoOverlay);

    // New key absent (-1 sentinel): derive from legacy bool.
    Check("absent + legacy true -> overlay", WallpaperModeFromStored(-1, true) == M::OverlayAlpha);
    Check("absent + legacy false -> fullscreen", WallpaperModeFromStored(-1, false) == M::Fullscreen);

    // Illegal stored values fall back to legacy derivation.
    Check("illegal 3 + legacy true -> overlay", WallpaperModeFromStored(3, true) == M::OverlayAlpha);
    Check("illegal 99 + legacy false -> fullscreen", WallpaperModeFromStored(99, false) == M::Fullscreen);
    Check("illegal -5 + legacy true -> overlay", WallpaperModeFromStored(-5, true) == M::OverlayAlpha);

    // Legacy bool written alongside new mode (downgrade compatibility).
    Check("legacy of fullscreen is false", !WallpaperModeLegacyOverlay(M::Fullscreen));
    Check("legacy of overlay is true", WallpaperModeLegacyOverlay(M::OverlayAlpha));
    Check("legacy of info is false (old fw shows fullscreen)", !WallpaperModeLegacyOverlay(M::InfoOverlay));

    // Overlay-alpha predicate matches existing overlay paths.
    Check("isOverlay fullscreen", !WallpaperModeIsOverlayAlpha(M::Fullscreen));
    Check("isOverlay overlay", WallpaperModeIsOverlayAlpha(M::OverlayAlpha));
    Check("isOverlay info", !WallpaperModeIsOverlayAlpha(M::InfoOverlay));

    // Round-trip: every mode survives store -> load with its synced legacy bool.
    for (M m : {M::Fullscreen, M::OverlayAlpha, M::InfoOverlay}) {
        const int32_t stored = static_cast<int32_t>(m);
        Check("roundtrip", WallpaperModeFromStored(stored, WallpaperModeLegacyOverlay(m)) == m);
    }

    std::printf("total: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
