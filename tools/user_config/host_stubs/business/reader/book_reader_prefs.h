#pragma once
#include <cstdint>
#include "config.h"
enum {
    kBookReaderSpacingPresetCount = 4,
    kBookReaderParaGapPresetCount = 4,
    kBookReaderMarginPresetCount = 4,
    kBookReaderFooterLegacyProgress = 1 << 1,
    kBookReaderFooterPercent = 1 << 4,
    kBookReaderFooterPages = 1 << 5,
    kBookReaderFooterDefault = (BOARD_READER_FOOTER_MASK_DEFAULT & ~kBookReaderFooterLegacyProgress) |
        ((BOARD_READER_FOOTER_MASK_DEFAULT & kBookReaderFooterLegacyProgress)
             ? kBookReaderFooterPercent | kBookReaderFooterPages : 0),
    kBookReaderFooterCustom = 2,
};
static inline bool BookReaderPrefsValidFooterPositions(uint32_t) { return true; }
