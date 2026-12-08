#pragma once

#include <cstddef>
#include "lvgl.h"

// 经典待机 UI（日期 / 天气 / 待办）。仅由 StandbyScreen 入口在判定无待机壁纸时调用。

/** @brief 在 root 上构建经典待机控件；as_overlay=true 时隐藏回首页按钮、待办不可点。 */
void StandbyClassic_Build(lv_obj_t* root, bool as_overlay);

/** @brief 在透明底 root 上构建資訊疊加卡片（上卡日期天氣、下卡清單）；show_todos=false 為精簡版。 */
void StandbyInfoOverlay_Build(lv_obj_t* root, bool show_todos);

/** @brief 標記單張資訊卡待重畫（Park 逐卡落墨前呼叫）；index 0=上卡、1=下卡。 */
void StandbyInfoOverlay_InvalidateCard(int index);

/** @brief 取得單張資訊卡的精確矩形（逐卡落墨裁剪用）；卡片不存在或隱藏時回傳 false。 */
bool StandbyInfoOverlay_GetCardArea(int index, lv_area_t* out);

/** @brief 資訊卡圓角半徑（落墨後還原圓角外像素用）。 */
int StandbyInfoOverlay_CardRadius();

/** @brief 启动日期填充 + 天气/清单刷新（须在 Build 之后）。 */
void StandbyClassic_StartRuntime();

/** @brief 停运行时刷新；可重复调用。 */
void StandbyClassic_StopRuntime();

/** @brief 清 UI 指针与 todos（Overlay 删除或页卸载后）。 */
void StandbyClassic_Teardown();
