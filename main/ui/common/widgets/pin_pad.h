#pragma once

#include <functional>
#include <string>
#include <lvgl.h>

/**
 * @brief 4 位數 PIN 輸入鍵盤（選人驗證與設定 PIN 共用）。
 *
 * 版面：標題、4 個圓點指示、錯誤訊息列、3×4 數字格
 * （1–9、清除、0、退格）、取消按鈕。輸滿 4 位自動呼叫
 * on_complete；呼叫端以 PinPadSetError 顯示錯誤並清空重輸。
 */
struct PinPadConfig {
    const char* title = nullptr;
    const char* hint = nullptr;
    std::function<void(const std::string& pin)> on_complete;
    std::function<void()> on_cancel;
};

/** @brief 在 parent 內建立 PIN 鍵盤（直向 flex 容器），回傳容器物件 */
lv_obj_t* PinPadCreate(lv_obj_t* parent, PinPadConfig config);

/** @brief 顯示錯誤訊息並清空已輸入位數 */
void PinPadSetError(lv_obj_t* pad, const char* text);

/** @brief 清空已輸入位數與錯誤訊息 */
void PinPadReset(lv_obj_t* pad);
