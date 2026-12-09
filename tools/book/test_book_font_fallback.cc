// Host tests for the upstream reader font default/fallback constants (89.24
// restores the factory values verbatim: misans_40 default,
// font_misans_regular_25 alt).
// Build: g++ -std=c++17 -I /tmp/hoststubs -I main tools/book/test_book_font_fallback.cc -o /tmp/test_book_font_fallback (esp_log.h stub)
#include <cstdio>
#include <cstring>
#include <string>
#include "infra/storage/sd_paths.h"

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

static bool EndsWith(const char* text, const char* suffix) {
    const size_t n = std::strlen(text);
    const size_t m = std::strlen(suffix);
    return n >= m && std::strcmp(text + n - m, suffix) == 0;
}

// Mirrors upstream EnsureBookFont order: preference -> default -> alt ->
// built-in UI font (returns 0/1/2, or -1 for built-in).
static int PickUpstream(bool pref_ok, bool default_ok, bool alt_ok) {
    if (pref_ok) return 0;
    if (default_ok) return 1;
    if (alt_ok) return 2;
    return -1;
}

int main() {
    // ---- 原廠常數（逐字回歸上游）----
    Check("default path is misans_40", EndsWith(SD_PATH_BOOK_FONT, "/misans_40_2.ef"));
    Check("alt path is factory long name", EndsWith(SD_PATH_BOOK_FONT_ALT, "/font_misans_regular_25_2.ef"));
    Check("default and alt share fonts dir",
          std::strncmp(SD_PATH_BOOK_FONT, SD_PATH_FONTS, std::strlen(SD_PATH_FONTS)) == 0 &&
              std::strncmp(SD_PATH_BOOK_FONT_ALT, SD_PATH_FONTS, std::strlen(SD_PATH_FONTS)) == 0);

    // ---- 上游找字型順序：偏好 → 預設 → 備用 → 內建 ----
    Check("preference hit", PickUpstream(true, true, true) == 0);
    Check("deleted preference falls to default", PickUpstream(false, true, true) == 1);
    Check("default missing falls to alt", PickUpstream(false, false, true) == 2);
    Check("all missing falls to builtin", PickUpstream(false, false, false) == -1);

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
