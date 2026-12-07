#pragma once

#include <lvgl.h>

/** @brief 建置設定＞對話＞人員與記憶頁（人員清單、預設對話、訪客模式） */
void SettingsPersonTab_Build(lv_obj_t* page);

/** @brief 重置人員與記憶頁（關閉所有覆蓋層並清除 UI 指標） */
void SettingsPersonTab_Reset();
