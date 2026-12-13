#pragma once

#include <lvgl.h>
#include "business/wallpaper/reading_standby_cover.h"

struct RasterImage;

// 閱讀待機封面：背景讀取預備好的待機尺寸封面快取，Park 時由顯示
// adapter 直接寫入幀緩衝（比照待機桌布）；C 版面另建書名進度文字區，
// 由逐卡落墨路徑重畫。載入失敗通知 standby_screen 退回既有 variant。

/** @brief 在 root 上建立封面待機（透明底；C 版面含書名進度區）。須在 LVGL 任務呼叫。 */
void StandbyCover_Build(lv_obj_t* root, ReadingStandbyCoverMode mode, const ReadingStandbySnapshot& snapshot);

/** @brief 背景讀取封面快取；須在 Build 之後呼叫。 */
void StandbyCover_StartLoad();

/** @brief 載入完成（成功或已退回既有 variant）；Park 前查詢。 */
bool StandbyCover_IsContentReady();

/** @brief LVGL 任務在 Park 時讀取；像素由本模組持有，直到 Teardown／ReleasePixels。 */
const RasterImage* StandbyCover_DecodedImage();

/** @brief 目前封面版面；未建立時回傳 Off。 */
ReadingStandbyCoverMode StandbyCover_Mode();

/** @brief C 版面書名進度區精確矩形（逐卡落墨裁剪用）；非 C 或未建立回傳 false。 */
bool StandbyCover_TextArea(lv_area_t* out);

/** @brief 標記 C 版面文字區待重畫（Park 逐卡落墨前呼叫）。 */
void StandbyCover_InvalidateText();

/** @brief 目標幀準備完成後釋放封面像素；不改變載入完成狀態。 */
void StandbyCover_ReleasePixels();

/** @brief 拆掉文字區引用並釋放像素；可重複呼叫。 */
void StandbyCover_Teardown();

/** @brief 封面載入失敗時由本模組呼叫（LVGL 任務）；standby_screen 實作退回既有 variant。 */
void StandbyCoverLoadFailed();
