#pragma once
#include <lvgl.h>

enum class ScreenKeyboardEvent {
    kInsert,     // 插入字符。
    kBackspace,  // 删除末尾字符。
    kClear,      // 清空输入。
    kConfirm,    // 勾选确认。
};
using ScreenKeyboardCallback = void (*)(ScreenKeyboardEvent, const char*, void*);  // 输入事件回调。

/** @brief 按当前屏幕高度比例获取四行键盘的首选高度。 */
lv_coord_t ScreenKeyboardPreferredHeight();

/** @brief 获取底部悬浮卡片的基础高度，包含统一留白 */
lv_coord_t ScreenKeyboardCardPreferredHeight();

/** @brief 五列注音鍵盤的首選高度（16/40，鍵高與四行鍵盤相當） */
lv_coord_t ScreenKeyboardTallPreferredHeight();

/** @brief 创建父容器底部的悬浮子卡片，随父容器显隐及清理，失败返回空指针 */
lv_obj_t* ScreenKeyboardCardCreate(lv_obj_t* parent);

/**
 * @brief 创建公共键盘，失败返回空指针
 * @param embedded 为 true 时嵌入已有公共卡片，供拼音候选栏组合使用
 */
lv_obj_t* ScreenKeyboardCreate(lv_obj_t* parent, ScreenKeyboardCallback callback, void* context = nullptr,
                               bool embedded = false);

/** @brief 恢复英文小写布局并重建按键 */
void ScreenKeyboardReset(lv_obj_t* keyboard);

/** @brief 将大小写键替换为语言切换键，按键布局及反馈沿用原键盘 */
struct ScreenKeyboardLanguageKey {
    const char* label = nullptr;     // 語言鍵文案（zh-TW 顯示下一個語言），由語言資源或靜態字串持有
    bool uppercase = false;          // 英文大寫狀態
    bool zhuyin_layout = false;      // 顯示大千式注音布局（10 欄 × 5 列，依手機排列）
    bool tall = false;               // 使用注音鍵盤高度（zh-TW 搜尋固定高度，避免模式切換跳動）
    const char* return_label = nullptr;  // 符號版面返回鍵文案（目前基本模式，如「注音」），為空顯示 abc
    bool show_switch = true;             // 是否顯示語言切換鍵（只勾一種輸入法時隱藏，空格吸收寬度）
    void (*switch_language)(void*) = nullptr;  // 語言鍵：循環切換輸入模式
};

void ScreenKeyboardSetLanguageKey(lv_obj_t* keyboard, const ScreenKeyboardLanguageKey& key);
