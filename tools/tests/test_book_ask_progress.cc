// Host tests for S12/S13 pure logic: page progress computation
// (book_page_progress.h) and resend-last-question state (book_ask_retry.h).
// Build: g++ -std=c++17 -I main tools/tests/test_book_ask_progress.cc -o /tmp/test_book_ask_progress
#include <cstdio>
#include "business/reader/book_ask_retry.h"
#include "business/reader/book_page_progress.h"

static int g_pass = 0;
static int g_fail = 0;
static void CheckProgress(const char* name, BookPageProgress got, int current, int total, bool show) {
    if (got.current == current && got.total == total && got.show == show) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s got=%d/%d show=%d want=%d/%d show=%d\n", name, got.current, got.total,
                    got.show ? 1 : 0, current, total, show ? 1 : 0);
    }
}
static void CheckNav(const char* name, BookAnswerNavState got, bool show, bool can_prev, bool can_next) {
    if (got.show == show && got.can_prev == can_prev && got.can_next == can_next) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s got=show:%d prev:%d next:%d want=show:%d prev:%d next:%d\n", name,
                    got.show ? 1 : 0, got.can_prev ? 1 : 0, got.can_next ? 1 : 0, show ? 1 : 0,
                    can_prev ? 1 : 0, can_next ? 1 : 0);
    }
}
static void CheckBool(const char* name, bool got, bool want) {
    if (got == want) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s got=%d want=%d\n", name, got ? 1 : 0, want ? 1 : 0);
    }
}

int main() {
    // Single page: no scroll range, progress hidden.
    CheckProgress("single page", BookComputePageProgress(0, 0, 100), 1, 1, false);
    // Degenerate step never divides by zero.
    CheckProgress("zero step", BookComputePageProgress(50, 50, 0), 1, 1, false);
    // Top of a multi-page answer.
    CheckProgress("top", BookComputePageProgress(0, 250, 100), 1, 4, true);
    // Mid-scroll: current from whole steps scrolled.
    CheckProgress("middle", BookComputePageProgress(200, 50, 100), 3, 4, true);
    // S13 core fix: scrolled to bottom with non-multiple distance is
    // the last page (old formula showed 3/4 here while next was grey).
    CheckProgress("bottom non-multiple", BookComputePageProgress(250, 0, 100), 4, 4, true);
    // Bottom exactly on a step boundary is also the last page.
    CheckProgress("bottom exact", BookComputePageProgress(200, 0, 100), 3, 3, true);
    // Exactly one step of scroll range = two pages.
    CheckProgress("one step range", BookComputePageProgress(0, 100, 100), 1, 2, true);
    // Negative inputs clamp to zero.
    CheckProgress("negative clamp", BookComputePageProgress(-10, -5, 100), 1, 1, false);

    // Answer nav buttons: single page hides both; multi-page keeps the
    // boundary side disabled/grey and the other side enabled.
    CheckNav("nav single page hidden", BookComputeAnswerNavState(0, 0), false, false, false);
    CheckNav("nav negative clamp hidden", BookComputeAnswerNavState(-10, -5), false, false, false);
    CheckNav("nav top next only", BookComputeAnswerNavState(0, 250), true, false, true);
    CheckNav("nav middle both", BookComputeAnswerNavState(200, 50), true, true, true);
    CheckNav("nav bottom prev only", BookComputeAnswerNavState(250, 0), true, true, false);
    CheckNav("nav tiny overflow shown", BookComputeAnswerNavState(0, 1), true, false, true);

    // Retry state: nothing to resend before any submit/failure.
    BookAskRetry retry;
    CheckBool("no resend initially", retry.CanResend(false), false);
    retry.MarkFailed();
    CheckBool("fail without submit no resend", retry.CanResend(false), false);
    // Failed text question (e.g. translate with target language) resends as-is.
    retry.RecordSubmit(false, "翻譯成英文");
    CheckBool("in flight no resend", retry.CanResend(false), false);
    retry.MarkFailed();
    CheckBool("failed can resend", retry.CanResend(false), true);
    CheckBool("busy blocks resend", retry.CanResend(true), false);
    CheckBool("question kept verbatim", retry.question == "翻譯成英文" && !retry.voice, true);
    // Resend records again and clears the failure until it resolves.
    retry.RecordSubmit(retry.voice, retry.question);
    CheckBool("resend in flight", retry.CanResend(false), false);
    retry.MarkSucceeded();
    CheckBool("success clears resend", retry.CanResend(false), false);
    // Voice ask failure resends via the voice path.
    retry.RecordSubmit(true, "");
    retry.MarkFailed();
    CheckBool("voice failed can resend", retry.CanResend(false) && retry.voice, true);
    // New session clears everything.
    retry.Clear();
    CheckBool("clear drops resend", !retry.CanResend(false) && !retry.has_last, true);

    // Footer pages: page-images mode shows book-wide page order, text books chapter pages.
    {
        const auto cbz = BookComputeFooterPages(true, 1, 12, 0, 1);
        CheckBool("footer cbz page 2 of 12", cbz.current == 2 && cbz.total == 12, true);
        const auto cbz_first = BookComputeFooterPages(true, 0, 12, 0, 1);
        CheckBool("footer cbz first page", cbz_first.current == 1 && cbz_first.total == 12, true);
        const auto text = BookComputeFooterPages(false, 3, 20, 4, 9);
        CheckBool("footer text chapter pages", text.current == 5 && text.total == 9, true);
        const auto clamp = BookComputeFooterPages(true, 99, 12, 0, 1);
        CheckBool("footer cbz clamp", clamp.current == 12 && clamp.total == 12, true);
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
