// Host tests for conversation tail-follow paging (89.8).
// Build: g++ -std=c++17 -I main tools/assistant/test_follow_tail.cc -o /tmp/test_follow_tail
#include <cstdio>
#include "ui/apps/assistant/assistant_follow_tail.h"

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
    // Following detection.
    Check("no pages follows", AssistantFollowingTail(0, 0));
    Check("single page follows", AssistantFollowingTail(0, 1));
    Check("last page follows", AssistantFollowingTail(2, 3));
    Check("old page not following", !AssistantFollowingTail(0, 3));
    Check("middle page not following", !AssistantFollowingTail(1, 3));

    // Streaming growth while following: advance to new last page.
    Check("follow advances", AssistantFollowTailPageIndex(true, false, -1, 0, 2) == 1);
    Check("follow stays last", AssistantFollowTailPageIndex(true, false, -1, 1, 2) == 1);
    Check("follow from empty", AssistantFollowTailPageIndex(true, false, -1, 0, 1) == 0);

    // Reading old page: streaming does not move the view.
    Check("reading old stays", AssistantFollowTailPageIndex(false, false, -1, 0, 3) == 0);
    Check("reading middle stays", AssistantFollowTailPageIndex(false, false, -1, 1, 3) == 1);

    // User speech (jump_to_new) while following: end at tail page even if chunk spans pages.
    Check("jump following ends tail", AssistantFollowTailPageIndex(true, true, 1, 1, 3) == 2);
    // User speech while reading old page: jump to pin (chunk start) page.
    Check("jump not following pin", AssistantFollowTailPageIndex(false, true, 2, 0, 4) == 2);
    Check("jump no pin goes last", AssistantFollowTailPageIndex(false, true, -1, 0, 4) == 3);
    Check("jump pin clamped", AssistantFollowTailPageIndex(false, true, 9, 0, 4) == 3);

    // Trim/clamp: page count shrinks below current index.
    Check("trim clamps current", AssistantFollowTailPageIndex(false, false, -1, 5, 2) == 1);
    Check("trim following last", AssistantFollowTailPageIndex(true, false, -1, 5, 2) == 1);
    Check("zero pages zero", AssistantFollowTailPageIndex(false, false, -1, 3, 0) == 0);
    Check("negative current zero", AssistantFollowTailPageIndex(false, false, -1, -2, 3) == 0);

    std::printf("TOTAL: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
