// Host tests for S6 reader back-key layer decision (confirm dialog on
// top, one layer per back press) and dialog callback target validity.
// Build: g++ -std=c++17 -I main tools/tests/test_book_back_layer.cc -o /tmp/test_book_back_layer
#include <cstdio>
#include "business/reader/book_back_layer.h"

static int g_pass = 0;
static int g_fail = 0;
static void Check(const char* name, BookBackLayer got, BookBackLayer want) {
    if (got == want) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s got=%d want=%d\n", name, static_cast<int>(got), static_cast<int>(want));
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
    // Nothing open: back falls through to the reader's own flow.
    Check("none", BookBackTopLayer({}), BookBackLayer::kNone);
    // Confirm dialog beats every lower layer (delete/append/unsaved/clear).
    Check("dialog over editor", BookBackTopLayer({true, false, false, false, true}),
          BookBackLayer::kConfirmDialog);
    Check("dialog over answer page", BookBackTopLayer({true, false, true, true, false}),
          BookBackLayer::kConfirmDialog);
    Check("dialog over translate menu", BookBackTopLayer({true, true, true, false, false}),
          BookBackLayer::kConfirmDialog);
    Check("dialog alone (selection clear-note)", BookBackTopLayer({true, false, false, false, false}),
          BookBackLayer::kConfirmDialog);
    // After the dialog closes, the next back press reaches the layer below.
    Check("editor after dialog closed", BookBackTopLayer({false, false, false, false, true}),
          BookBackLayer::kNoteEditor);
    Check("answer page after dialog closed", BookBackTopLayer({false, false, true, true, false}),
          BookBackLayer::kAnswerPage);
    // Existing layering preserved (closing tiers, Abel 2026-12-11).
    Check("translate menu over question page", BookBackTopLayer({false, true, true, false, false}),
          BookBackLayer::kTranslateMenu);
    Check("answer page over editor below", BookBackTopLayer({false, false, true, true, true}),
          BookBackLayer::kAnswerPage);
    Check("question page over editor below", BookBackTopLayer({false, false, true, false, true}),
          BookBackLayer::kAiPanel);
    Check("editor alone", BookBackTopLayer({false, false, false, false, true}), BookBackLayer::kNoteEditor);
    // Stale answer-page flag without the panel must not swallow back.
    Check("stale answer flag", BookBackTopLayer({false, false, false, true, false}), BookBackLayer::kNone);
    Check("stale answer flag over editor", BookBackTopLayer({false, false, false, true, true}),
          BookBackLayer::kNoteEditor);

    // Dialog callback target: same editor instance only.
    CheckBool("target same generation", BookDialogTargetValid(true, 3, 3), true);
    CheckBool("target editor closed", BookDialogTargetValid(false, 3, 3), false);
    CheckBool("target reopened (id reset)", BookDialogTargetValid(true, 3, 4), false);
    CheckBool("target unregistered", BookDialogTargetValid(true, 0, 0), false);

    std::printf("%d/%d passed\n", g_pass, g_pass + g_fail);
    return g_fail == 0 ? 0 : 1;
}
