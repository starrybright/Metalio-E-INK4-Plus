#pragma once

#include <string>
#include "lvgl.h"

// 百问 AI 页面：管理会话内容、PPT 状态和按键语义。
class AssistantScreen {
public:
    /** @brief 创建百问页 */
    static lv_obj_t* Create();

    /**
     * @brief 對話畫面 scr（89.36 橋接覆蓋頁的父物件）。
     * 畫面未載入或已卸載時回傳 nullptr；呼叫端仍須檢查有效性。
     */
    static lv_obj_t* ScreenObject();

    /** @brief 当前服务的应用名称；首页使用 compact 英文缩写 */
    static const char* DisplayName(bool compact = false);

};
