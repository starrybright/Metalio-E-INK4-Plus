#pragma once

#include <lvgl.h>
#include "ui/common/drawing/ui_scale.h"

/** @brief 人員列高度（狀態欄下方，正文高度須扣除） */
constexpr lv_coord_t kAssistantPersonStripH = UiSy(40);

/** @brief 目前人員列實際高度：僅小智服務商顯示人員列，其餘服務商為 0（版面回收高度） */
lv_coord_t AssistantPerson_StripHeight();

/** @brief 在對話畫面建立人員列（標記點＋名稱＋切換入口），位於狀態欄正下方 */
void AssistantPerson_BuildStrip(lv_obj_t* scr, lv_coord_t header_h);

/**
 * @brief 對話畫面載入時處理人員解析與工作階段啟動。
 * 固定預設直接啟動；每次詢問先顯示選人覆蓋層，選定或逾時（15 秒）後
 * 以選定人員啟動，確保 hello 帶正確 person_id。
 */
void AssistantPerson_OnScreenLoaded(bool hold_through);

/** @brief 對話畫面卸載時關閉選人覆蓋層並清除指標 */
void AssistantPerson_OnScreenUnloaded();

/**
 * @brief 對話內容被明確清除（Assistant_ClearSession）時的通知：
 * 丟棄目前人員的快照（保存快照流程內部呼叫時以旗標抑制）。
 */
void AssistantPerson_OnSessionCleared();
