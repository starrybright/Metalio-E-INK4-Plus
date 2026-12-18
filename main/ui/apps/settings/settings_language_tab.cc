#include <cstring>
#include "ui/apps/settings/settings_tabs.h"
#include "assets/lang_config.h"
#include "business/ime/ime_prefs.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_screen.h"
#include "ui/common/runtime/screen_common_nav.h"

struct SettingsLangOption {
    const char* code;        // 语言码
    const char* const* title;  // 选项标题
};

static constexpr SettingsLangOption kLangOptions[] = {
    {"zh-CN", &LangString_SETTINGS_LANG_ZH_CN},
    {"zh-TW", &LangString_SETTINGS_LANG_ZH_TW},
    {"en-US", &LangString_SETTINGS_LANG_EN_US},
};
static constexpr int kLangOptionCount = sizeof(kLangOptions) / sizeof(kLangOptions[0]);

struct SettingsLangUi {
    lv_obj_t* rows[kLangOptionCount] = {};  // 语言选项行
    lv_obj_t* ime_zhuyin = nullptr;         // 輸入法開關：注音（僅 zh-TW）
    lv_obj_t* ime_pinyin = nullptr;         // 輸入法開關：拼音
    lv_obj_t* ime_english = nullptr;        // 輸入法開關：英文
};

static SettingsLangUi s_ui;

static void RefreshLangOptions() {
    for (int i = 0; i < kLangOptionCount; ++i) {
        if (s_ui.rows[i] != nullptr) {
            SettingsSetListRowCurrent(s_ui.rows[i],
                                  std::strcmp(LangCode, kLangOptions[i].code) == 0);
        }
    }
}

static void RefreshImeOptions() {
    const ImeEnabled enabled = ImePrefsGet();
    if (s_ui.ime_zhuyin != nullptr) {
        lv_obj_set_state(s_ui.ime_zhuyin, LV_STATE_CHECKED, enabled.zhuyin);
    }
    if (s_ui.ime_pinyin != nullptr) {
        lv_obj_set_state(s_ui.ime_pinyin, LV_STATE_CHECKED, enabled.pinyin);
    }
    if (s_ui.ime_english != nullptr) {
        lv_obj_set_state(s_ui.ime_english, LV_STATE_CHECKED, enabled.english);
    }
}

static void OnLangOptionClicked(lv_event_t* e) {
    const char* code = static_cast<const char*>(lv_event_get_user_data(e));
    if (code == nullptr || std::strcmp(LangCode, code) == 0) {
        return;
    }
    // 内存先切；NVS 由 SetLanguage 异步落盘（勿在 LVGL 任务直接写 flash）
    LangSetLanguage(code, true);
    ScreenNavigateReplace(SettingsScreen::CreateCurrent);
}

static void OnImeOptionClicked(lv_event_t* e) {
    lv_obj_t* target = lv_event_get_current_target_obj(e);
    const bool on = lv_obj_has_state(target, LV_STATE_CHECKED);
    ImeEnabled enabled = ImePrefsGet();
    if (target == s_ui.ime_zhuyin) {
        enabled.zhuyin = on;
    } else if (target == s_ui.ime_pinyin) {
        enabled.pinyin = on;
    } else if (target == s_ui.ime_english) {
        enabled.english = on;
    } else {
        return;
    }
    // 至少保留一種：取消最後一種不生效，開關彈回
    const int count = (enabled.zhuyin ? 1 : 0) + (enabled.pinyin ? 1 : 0) + (enabled.english ? 1 : 0);
    if (count == 0) {
        RefreshImeOptions();
        return;
    }
    ImePrefsSet(enabled);
    RefreshImeOptions();
}

void SettingsLanguageTab_Build(lv_obj_t* page) {
    s_ui = {};

    auto* section = SettingsCreateSection(page, LangString_SETTINGS_LANG_TITLE);

    auto* group = SettingsCreateListGroup(section);
    for (int i = 0; i < kLangOptionCount; ++i) {
        s_ui.rows[i] = SettingsCreateListRow(group, *kLangOptions[i].title, "", OnLangOptionClicked,
                                               reinterpret_cast<intptr_t>(kLangOptions[i].code), false);
    }

    auto* ime_section = SettingsCreateSection(page, LangString_SETTINGS_IME_TITLE);
    auto* ime_group = SettingsCreateListGroup(ime_section);
    if (LangIsTraditional()) {
        s_ui.ime_zhuyin = SettingsCreateToggle(ime_group, LangString_IME_MODE_ZHUYIN, OnImeOptionClicked);
    }
    s_ui.ime_pinyin = SettingsCreateToggle(ime_group, LangString_IME_MODE_PINYIN, OnImeOptionClicked);
    s_ui.ime_english = SettingsCreateToggle(ime_group, LangString_IME_MODE_ENGLISH, OnImeOptionClicked);
    SettingsCreateSectionHint(ime_section, LangString_SETTINGS_IME_HINT);

    RefreshLangOptions();
    RefreshImeOptions();
}

void SettingsLanguageTab_Reset() {
    s_ui = {};
}
