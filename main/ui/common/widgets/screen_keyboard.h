#pragma once
#include <lvgl.h>

enum class ScreenKeyboardEvent {
    kInsert,     // 插入字符。
    kBackspace,  // 删除末尾字符。
    kClear,      // 清空输入。
    kConfirm,    // 勾选确认。
    kLayout,     // 键盘尺寸更新。
};
using ScreenKeyboardCallback = void (*)(ScreenKeyboardEvent, const char*, void*);  // 输入事件回调。

/** @brief 按当前屏幕高度比例获取四行键盘的首选高度。 */
lv_coord_t ScreenKeyboardPreferredHeight();

/** @brief 五列注音键盘的首选高度（16/40，键高与四行键盘相當）。 */
lv_coord_t ScreenKeyboardTallPreferredHeight();

/** @brief 创建与 Wi-Fi 输入一致的墨水屏键盘，失败返回空指针 */
lv_obj_t* ScreenKeyboardCreate(lv_obj_t* parent, ScreenKeyboardCallback callback, void* context = nullptr);

/** @brief 恢复英文小写布局并重建按键 */
void ScreenKeyboardReset(lv_obj_t* keyboard);

/** @brief 停止输入反馈并取消待处理确认，保留键盘对象 */
void ScreenKeyboardPause(lv_obj_t* keyboard);

struct ScreenKeyboardLanguageKey {
    const char* label = nullptr;     // 语言键文案（当前输入模式），由语言资源或静态字符串持有
    bool uppercase = false;          // 英文大写状态
    bool zhuyin_layout = false;      // 显示大千式注音布局（11 栏 × 5 列）
    bool tall = false;               // 使用注音键盘高度（zh-TW 搜索固定高度，避免模式切换跳动）
    const char* alt_label = nullptr;  // 注音布局的直接切换键文案（如「拼音」），为空则不显示
    void (*switch_language)(void*) = nullptr;  // 语言键：循环切换输入模式
    void (*switch_alt)(void*) = nullptr;       // 直接切换键：切到 alt_label 对应模式
};

/** @brief 将大小写键替换为语言切换键，按键布局及反馈沿用原键盘 */
void ScreenKeyboardSetLanguageKey(lv_obj_t* keyboard, const ScreenKeyboardLanguageKey& key);
