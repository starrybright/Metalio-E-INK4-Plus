/**
 * @file touch_point_select.h
 * @brief FT6336U 雙觸點選擇純函式（89.29 螢幕最下緣修復）。
 *
 * 拇指按在螢幕最下緣時，接觸面跨螢幕與蓋板鍵區，FT6336U 可能回報
 * 兩個觸點（螢幕側＋蓋板側）。舊驅動只讀第一觸點，第一觸點若是
 * 蓋板側，整次按壓被判蓋板鍵抑制、UI 無反應。本標頭抽出選擇規則
 * 供驅動與主機測試共用：
 * - 優先取 UI 側觸點（raw_y < vk_y - tol 且非蓋板命中）；
 * - 兩點皆 UI 側取第一點（維持既有行為）；
 * - 無 UI 側觸點時取第一個有效觸點（蓋板流程不變）；
 * - 無有效觸點回 -1（呼叫端走既有 release 路徑）。
 */
#ifndef TOUCH_POINT_SELECT_H
#define TOUCH_POINT_SELECT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool valid;  // 事件碼為 DOWN 或 CONTACT
    int raw_x;
    int raw_y;
} touch_raw_point_t;

/** 蓋板鍵命中：raw_y 在 vk_y±tol 內且 raw_x 對上任一蓋板鍵 x±tol。 */
static inline bool TouchPointIsCoverHit(int raw_x, int raw_y, int vk_y, int tol, const int* vk_xs, int vk_count) {
    if (raw_y < vk_y - tol || raw_y > vk_y + tol) {
        return false;
    }
    for (int i = 0; i < vk_count; ++i) {
        const int dx = raw_x - vk_xs[i];
        if (dx >= -tol && dx <= tol) {
            return true;
        }
    }
    return false;
}

/** UI 側觸點：位於蓋板判定帶上方且非蓋板命中。 */
static inline bool TouchPointIsUiSide(int raw_x, int raw_y, int vk_y, int tol, const int* vk_xs, int vk_count) {
    return raw_y < vk_y - tol && !TouchPointIsCoverHit(raw_x, raw_y, vk_y, tol, vk_xs, vk_count);
}

/**
 * 從 pts[0..count) 選觸點，回傳索引或 -1。
 * 規則：第一個有效 UI 側觸點優先；否則第一個有效觸點。
 */
static inline int TouchSelectPointIndex(const touch_raw_point_t* pts, int count, int vk_y, int tol, const int* vk_xs,
                                        int vk_count) {
    int first_valid = -1;
    for (int i = 0; i < count; ++i) {
        if (!pts[i].valid) {
            continue;
        }
        if (first_valid < 0) {
            first_valid = i;
        }
        if (TouchPointIsUiSide(pts[i].raw_x, pts[i].raw_y, vk_y, tol, vk_xs, vk_count)) {
            return i;
        }
    }
    return first_valid;
}

#ifdef __cplusplus
}
#endif

#endif  // TOUCH_POINT_SELECT_H
