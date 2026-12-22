#pragma once

#include <lvgl.h>
#include "business/reader/reader_types.h"
#include "ui/common/drawing/rendering/epd_content_policy.h"

/**
 * @brief 将阅读位图挂到槽位控件
 * @param role 位图的显示用途，插图居中显示，正文保留页面排版位置
 * @note 頁面圖模式在此套去白邊／guided 格／對比 LUT 後處理；
 *       快取存原始解碼圖，開關切換只重跑顯示、不失效快取。
 */
void AttachPageImageToSlot(lv_obj_t* slot, RasterImage* heap_img, EpdContentRole role);

/** @brief 启动页图解码与逐项预取，非零方向更新阅读方向，零值沿用上次方向。 */
void StartPageImageWorker(int direction = 0);

/** @brief Guided view 分段放大是否開啟（頁面圖專用，會話狀態） */
bool BookGuidedViewEnabled();

/** @brief 開關 guided view；開啟停在目前頁第一格，呼叫端負責重繪 */
void BookGuidedViewSetEnabled(bool enabled);

/**
 * @brief Guided view 逐格推進：dir>0 下一格、dir<0 上一格。
 * @return true=已在同頁換格（呼叫端重繪）；false=格已走完，
 *         呼叫端應換頁，換頁後格序自動停在第一格（往前）或
 *         最後一格（往回）。
 */
bool BookGuidedViewAdvance(int dir);

/** @brief 非逐頁導航（目錄／書籤／進度跳轉）後格序回第一格 */
void BookGuidedViewResetCell();

/**
 * @brief 頁面圖解碼目標尺寸：guided 開啟解 2x 供放大裁切，
 *        去白邊開啟解 1.25x 供裁後放大，其餘視口尺寸。
 *        快取鍵含尺寸，各模式互不污染。
 */
void BookPageImageDecodeSize(int item_w, int item_h, int* out_w, int* out_h);
