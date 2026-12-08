#pragma once

#include <cstdint>

// 縮圖上墨合併策略：完成先累積，防抖 200ms、上限 600ms 或累積滿 4 張即批次上墨。
constexpr int64_t kThumbPaintDebounceMs = 200;
constexpr int64_t kThumbPaintMaxWaitMs = 600;
constexpr int kThumbPaintMaxBatch = 4;

/** @brief 是否應立即批次上墨（累積張數達上限或等待達上限）。 */
inline bool ThumbPaintShouldFlush(int dirty_count, int64_t elapsed_ms) {
    return dirty_count >= kThumbPaintMaxBatch || elapsed_ms >= kThumbPaintMaxWaitMs;
}

/** @brief 下一次上墨的等待毫秒：防抖與上限取小，至少 1ms。 */
inline int64_t ThumbPaintNextDelayMs(int64_t elapsed_ms) {
    const int64_t remaining = kThumbPaintMaxWaitMs - elapsed_ms;
    if (remaining <= 0) {
        return 1;
    }
    return remaining < kThumbPaintDebounceMs ? remaining : kThumbPaintDebounceMs;
}
