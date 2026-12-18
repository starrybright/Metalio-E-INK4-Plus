#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <lvgl.h>
#include "ui/apps/settings/settings_conversation_tab.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "business/conversation/chat_cloud.h"
#include "business/conversation/conversation_settings.h"
#include "business/conversation/xiaozhi_url.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/apps/settings/settings_tabs.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/page_lifecycle.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/screen_keyboard.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"

struct SettingsConversationUi {
    lv_obj_t* toggle = nullptr;
    lv_obj_t* status_lbl = nullptr;
    lv_obj_t* cloud_status_lbl = nullptr;
    lv_obj_t* provider_rows[kChatCloudProviderCount] = {};
    lv_obj_t* person_section = nullptr;
    lv_obj_t* url_row = nullptr;
    lv_obj_t* url_title_lbl = nullptr;
    lv_obj_t* url_value_lbl = nullptr;
    lv_obj_t* url_hint_lbl = nullptr;
    bool alive = false;
    bool known = false;
    bool enabled = true;
};

static SettingsConversationUi s_ui;
static UiPageLifecycle s_page;
static ConversationSettingsRequest s_request;

static lv_obj_t* s_url_keyboard_panel = nullptr;  // 位址鍵盤遮罩。
static lv_obj_t* s_url_confirm_panel = nullptr;   // 位址確認遮罩。
static lv_obj_t* s_url_hint = nullptr;            // 鍵盤內提示。
static lv_obj_t* s_url_input = nullptr;           // 靜態輸入文本。
static lv_obj_t* s_url_box = nullptr;             // 輸入框。
static lv_obj_t* s_url_keyboard = nullptr;        // 與 Wi-Fi 共用的鍵盤。
static char s_edited_url[kXiaozhiOtaUrlMaxLength + 1] = {};   // 目前編輯內容。
static char s_pending_url[kXiaozhiOtaUrlMaxLength + 1] = {};  // 勾選時凍結的待確認位址。
static bool s_url_for_selfhost = false;  // 本次編輯目標：true=小智自架位址，false=小智位址。
static UiModal s_url_modal;

static constexpr int kConversationContentPad = UiSx(14);  // 對話頁內邊距，與設定頁一致。

static bool SettingsBusy() {
    return s_request && !s_request->completed.load(std::memory_order_acquire);
}

static void RefreshOptions();

static void SetStatusText(lv_obj_t* label, const char* text) {
    if (label != nullptr) {
        lv_label_set_text(label, text != nullptr ? text : "");
        if (text != nullptr && text[0] != '\0') {
            lv_obj_clear_flag(label, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void SetStatus(const char* text) {
    SetStatusText(s_ui.status_lbl, text);
}

static void SetCloudStatus(const char* text) {
    SetStatusText(s_ui.cloud_status_lbl, text);
}

static lv_obj_t* MakeStatusLabel(lv_obj_t* parent) {
    auto* label = lv_label_create(parent);
    lv_label_set_text(label, "");
    lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_width(label, lv_pct(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

static void RefreshOptions() {
    const bool busy = SettingsBusy();
    if (s_ui.toggle) {
        lv_obj_set_state(s_ui.toggle, LV_STATE_CHECKED, s_ui.known && s_ui.enabled);
        lv_obj_set_state(s_ui.toggle, LV_STATE_DISABLED, busy || !s_ui.known);
    }
    const int saved = static_cast<int>(ChatCloudSavedProvider());
    for (int i = 0; i < kChatCloudProviderCount; ++i) {
        if (s_ui.provider_rows[i] != nullptr) {
            SettingsSetListRowCurrent(s_ui.provider_rows[i], i == saved);
            lv_obj_set_state(s_ui.provider_rows[i], LV_STATE_DISABLED, busy);
        }
    }
    if (s_ui.url_row != nullptr) {
        // 位址列依已儲存服務商綁定：小智→xz_ota_url、小智自架→sh_ota_url，其餘隱藏。
        const bool selfhost = ChatCloudSavedProvider() == ChatCloudProvider::XiaozhiSelfhost;
        const bool xiaozhi = ChatCloudSavedProvider() == ChatCloudProvider::Xiaozhi;
        if (selfhost || xiaozhi) {
            lv_obj_clear_flag(s_ui.url_row, LV_OBJ_FLAG_HIDDEN);
            if (s_ui.url_hint_lbl != nullptr) {
                lv_obj_clear_flag(s_ui.url_hint_lbl, LV_OBJ_FLAG_HIDDEN);
                lv_label_set_text(s_ui.url_hint_lbl, selfhost ? LangString_SETTINGS_CONV_SH_URL_SECTION_HINT
                                                               : LangString_SETTINGS_CONV_XZ_URL_SECTION_HINT);
            }
            if (s_ui.url_title_lbl != nullptr) {
                lv_label_set_text(s_ui.url_title_lbl,
                                  selfhost ? LangString_SETTINGS_CONV_SH_URL_TITLE : LangString_SETTINGS_CONV_XZ_URL_TITLE);
            }
            if (s_ui.url_value_lbl != nullptr) {
                const std::string effective_url =
                    selfhost ? ChatCloudSelfhostEffectiveOtaUrl() : ChatCloudXiaozhiEffectiveOtaUrl();
                if (effective_url != lv_label_get_text(s_ui.url_value_lbl)) {
                    lv_label_set_text(s_ui.url_value_lbl, effective_url.c_str());
                }
            }
        } else {
            lv_obj_add_flag(s_ui.url_row, LV_OBJ_FLAG_HIDDEN);
            if (s_ui.url_hint_lbl != nullptr) {
                lv_obj_add_flag(s_ui.url_hint_lbl, LV_OBJ_FLAG_HIDDEN);
            }
        }
        lv_obj_set_state(s_ui.url_row, LV_STATE_DISABLED, busy);
    }
    if (s_ui.person_section != nullptr) {
        // 分人記憶僅小智自架服務商支援；依已儲存服務商即時顯示/隱藏入口。
        const bool selfhost = ChatCloudSavedProvider() == ChatCloudProvider::XiaozhiSelfhost;
        if (selfhost) {
            lv_obj_clear_flag(s_ui.person_section, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_ui.person_section, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void PollConversationSettings() {
    if (!s_request || !s_request->completed.load(std::memory_order_acquire)) {
        return;
    }
    auto result = std::move(s_request);
    if (result->operation == ConversationSettingsOperation::SaveProvider ||
        result->operation == ConversationSettingsOperation::SaveXiaozhiUrl ||
        result->operation == ConversationSettingsOperation::SaveSelfhostUrl) {
        // 保存成功後由業務層請求重啟，狀態文字保留到重啟為止。
        SetCloudStatus(result->ok ? LangString_SETTINGS_CONV_SAVING_REBOOT
                                  : (result->error[0] ? result->error : LangString_SETTINGS_CONV_REQUEST_FAIL));
        RefreshOptions();
        return;
    }
    if (result->ok) {
        s_ui.known = true;
        s_ui.enabled = result->enabled;
        SetStatus("");
    } else {
        SetStatus(result->error[0] ? result->error : LangString_SETTINGS_CONV_REQUEST_FAIL);
    }
    RefreshOptions();
}

static void OnOptionClicked(lv_event_t* event) {
    if (SettingsBusy()) {
        return;
    }
    const bool enabled = lv_obj_has_state(lv_event_get_current_target_obj(event), LV_STATE_CHECKED);
    if (s_ui.known && s_ui.enabled == enabled) {
        return;
    }
    s_request = ConversationSettingsSaveTts(enabled);
    SetStatus(s_request ? (enabled ? LangString_SETTINGS_CONV_ENABLING : LangString_SETTINGS_CONV_DISABLING)
                        : LangString_SETTINGS_CONV_BUSY);
    RefreshOptions();
}

static void OnProviderClicked(lv_event_t* event) {
    if (SettingsBusy()) {
        return;
    }
    const auto provider =
        static_cast<ChatCloudProvider>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    if (provider == ChatCloudSavedProvider()) {
        return;
    }
    s_request = ConversationSettingsSaveProvider(provider);
    SetCloudStatus(s_request ? LangString_SETTINGS_CONV_SAVING_REBOOT : LangString_SETTINGS_CONV_BUSY);
    RefreshOptions();
}

static void StripContainer(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t* MakeActionButton(lv_obj_t* parent, const char* label, lv_event_cb_t callback) {
    lv_obj_t* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_height(btn, kScreenOptionH);
    lv_obj_set_style_pad_hor(btn, kScreenOptionPad, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, callback, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_font(lbl, UiFont(), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    ScreenStyleSelectable(btn, lbl, false);
    return btn;
}

static void CloseUrlConfirmation() {
    if (s_url_confirm_panel != nullptr) {
        lv_obj_delete(s_url_confirm_panel);
    }
}

static void CloseUrlKeyboard() {
    CloseUrlConfirmation();
    if (s_url_keyboard_panel != nullptr) {
        lv_obj_delete(s_url_keyboard_panel);
    }
}

static void RefreshUrlInput() {
    if (s_url_input == nullptr) {
        return;
    }
    const char* tail = s_edited_url;
    const auto* font = UiFont();
    const int width = lv_obj_get_content_width(s_url_box) - UiSx(12);
    lv_point_t size;
    while (true) {
        lv_text_get_size(&size, tail, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (width <= 0 || size.x <= width || *tail == '\0') {
            break;
        }
        do {
            ++tail;
        } while ((static_cast<unsigned char>(*tail) & 0xC0) == 0x80);
    }
    lv_label_set_text(s_url_input, tail);
    lv_obj_set_width(s_url_input, size.x > 0 ? size.x : 1);
}

static void ShowUrlConfirmation() {
    if (s_url_confirm_panel != nullptr) {
        return;
    }
    const std::string trimmed = XiaozhiOtaUrlTrim(s_edited_url);
    if (!trimmed.empty() && !XiaozhiOtaUrlValid(trimmed)) {
        lv_label_set_text(s_url_hint, LangString_SETTINGS_CONV_XZ_URL_INVALID);
        return;
    }
    std::snprintf(s_pending_url, sizeof(s_pending_url), "%s", trimmed.c_str());
    // 上游鍵盤已無待處理的按壓回饋，確認對話框開啟時不需暫停鍵盤。
    auto* mask = lv_obj_create(lv_screen_active());
    s_url_confirm_panel = mask;
    s_url_modal.Bind(mask, [](void*) { CloseUrlConfirmation(); });
    StripContainer(mask);
    lv_obj_set_size(mask, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t* e) {
            if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
                CloseUrlConfirmation();
            }
        },
        LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(mask, [](lv_event_t*) { s_url_confirm_panel = nullptr; }, LV_EVENT_DELETE, nullptr);
    auto* card = lv_obj_create(mask);
    StripContainer(card);
    lv_obj_set_width(card, LV_HOR_RES - UiSx(80));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, UiSx(20), 0);
    lv_obj_set_style_pad_row(card, UiSy(20), 0);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_image_src(card, nullptr, 0);
    lv_obj_set_style_border_width(card, kScreenBorderW, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_radius(card, kScreenOptionRadius, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_center(card);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    auto* message = lv_label_create(card);
    lv_label_set_text_fmt(message, LangString_SETTINGS_CONV_XZ_URL_CONFIRM_FMT,
                          XiaozhiEffectiveOtaUrl(s_pending_url).c_str());
    lv_obj_set_width(message, lv_pct(100));
    lv_label_set_long_mode(message, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(message, UiFont(), 0);
    lv_obj_set_style_text_color(message, UiColorForeground(), 0);
    lv_obj_clear_flag(message, LV_OBJ_FLAG_CLICKABLE);
    auto* row = lv_obj_create(card);
    StripContainer(row);
    lv_obj_set_size(row, lv_pct(100), kScreenOptionH);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, kScreenOptionGap, 0);
    auto* cancel = MakeActionButton(row, LangString_COMMON_CANCEL, [](lv_event_t*) { CloseUrlConfirmation(); });
    auto* confirm = MakeActionButton(row, LangString_SETTINGS_CONV_XZ_URL_CONFIRM, [](lv_event_t*) {
        s_request = s_url_for_selfhost ? ConversationSettingsSaveSelfhostUrl(s_pending_url)
                                       : ConversationSettingsSaveXiaozhiUrl(s_pending_url);
        CloseUrlKeyboard();
        SetCloudStatus(s_request ? LangString_SETTINGS_CONV_SAVING_REBOOT : LangString_SETTINGS_CONV_BUSY);
        RefreshOptions();
    });
    for (auto* button : {cancel, confirm}) {
        lv_obj_set_width(button, 0);
        lv_obj_set_flex_grow(button, 1);
        lv_obj_add_event_cb(button, ScreenFitButtonLabelOnSize, LV_EVENT_SIZE_CHANGED, lv_obj_get_child(button, 0));
    }
}

static void OpenUrlKeyboard() {
    if (s_url_keyboard_panel != nullptr || SettingsBusy()) {
        return;
    }
    auto* mask = lv_obj_create(lv_screen_active());
    s_url_keyboard_panel = mask;
    StripContainer(mask);
    lv_obj_set_size(mask, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t* e) {
            if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
                CloseUrlKeyboard();
            }
        },
        LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t*) {
            s_url_keyboard_panel = nullptr;
            s_url_input = s_url_hint = s_url_box = s_url_keyboard = nullptr;
            s_edited_url[0] = s_pending_url[0] = '\0';
        },
        LV_EVENT_DELETE, nullptr);
    auto* panel = lv_obj_create(mask);
    StripContainer(panel);
    lv_obj_set_size(panel, lv_pct(100), ScreenKeyboardPreferredHeight() + UiSy(210) + kConversationContentPad * 2);
    lv_obj_align(panel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel, UiColorForeground(), 0);
    lv_obj_set_style_border_width(panel, kScreenBorderW, 0);
    lv_obj_set_style_pad_all(panel, kConversationContentPad, 0);
    lv_obj_set_style_pad_row(panel, UiSy(8), 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        panel,
        [](lv_event_t* e) {
            if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
                CloseUrlKeyboard();
            }
        },
        LV_EVENT_CLICKED, nullptr);
    s_url_for_selfhost = ChatCloudSavedProvider() == ChatCloudProvider::XiaozhiSelfhost;
    s_url_hint = lv_label_create(panel);
    lv_label_set_text(s_url_hint,
                      s_url_for_selfhost ? LangString_SETTINGS_CONV_SH_URL_HINT : LangString_SETTINGS_CONV_XZ_URL_HINT);
    lv_obj_set_width(s_url_hint, lv_pct(100));
    lv_label_set_long_mode(s_url_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_url_hint, UiFont(), 0);
    lv_obj_set_style_text_color(s_url_hint, UiColorForeground(), 0);
    lv_obj_clear_flag(s_url_hint, LV_OBJ_FLAG_CLICKABLE);
    s_url_box = lv_obj_create(panel);
    StripContainer(s_url_box);
    lv_obj_set_size(s_url_box, lv_pct(100), UiSy(64));
    lv_obj_set_style_border_width(s_url_box, kScreenBorderW, 0);
    lv_obj_set_style_border_color(s_url_box, UiColorForeground(), 0);
    lv_obj_set_style_pad_hor(s_url_box, UiSx(10), 0);
    lv_obj_set_flex_flow(s_url_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_url_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_url_box, LV_OBJ_FLAG_CLICKABLE);
    s_url_input = lv_label_create(s_url_box);
    lv_label_set_long_mode(s_url_input, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(s_url_input, UiFont(), 0);
    lv_obj_set_style_text_color(s_url_input, UiColorForeground(), 0);
    lv_obj_clear_flag(s_url_input, LV_OBJ_FLAG_CLICKABLE);
    static const lv_point_precise_t cursor_points[] = {
        {0, 0}, {UiSx(8), 0}, {UiSx(4), 0}, {UiSx(4), UiSy(38)}, {0, UiSy(38)}, {UiSx(8), UiSy(38)}};
    auto* cursor = lv_line_create(s_url_box);
    lv_line_set_points(cursor, cursor_points, 6);
    lv_obj_set_style_line_width(cursor, UiSx(2), 0);
    lv_obj_set_style_line_color(cursor, UiColorForeground(), 0);
    lv_obj_clear_flag(cursor, LV_OBJ_FLAG_CLICKABLE);
    std::snprintf(s_edited_url, sizeof(s_edited_url), "%s",
                  s_url_for_selfhost ? ChatCloudSelfhostStoredOtaUrl().c_str()
                                     : ChatCloudXiaozhiStoredOtaUrl().c_str());
    s_url_keyboard = ScreenKeyboardCreate(panel, s_url_input, [](ScreenKeyboardEvent event, const char* text, void*) {
        size_t length = std::strlen(s_edited_url);
        switch (event) {
            case ScreenKeyboardEvent::kInsert:
                if (length + std::strlen(text) < sizeof(s_edited_url)) {
                    std::strcat(s_edited_url, text);
                }
                break;
            case ScreenKeyboardEvent::kBackspace:
                if (length > 0) {
                    do {
                        --length;
                    } while (length > 0 && (static_cast<unsigned char>(s_edited_url[length]) & 0xC0) == 0x80);
                    s_edited_url[length] = '\0';
                }
                break;
            case ScreenKeyboardEvent::kClear:
                s_edited_url[0] = '\0';
                break;
            case ScreenKeyboardEvent::kConfirm:
                ShowUrlConfirmation();
                return;
        }
        RefreshUrlInput();
    }, nullptr, true);
    if (s_url_keyboard == nullptr) {
        CloseUrlKeyboard();
        return;
    }
    // embedded 回傳 kb->root（參與面板 flex）；Reset 會改 root 高度，須先 Reset 再設彈性尺寸。
    ScreenKeyboardReset(s_url_keyboard);
    lv_obj_set_height(s_url_keyboard, 0);
    lv_obj_set_flex_grow(s_url_keyboard, 1);
    lv_obj_update_layout(panel);
    RefreshUrlInput();
}

static void OnUrlRowClicked(lv_event_t*) {
    OpenUrlKeyboard();
}

void SettingsConversationTab_Build(lv_obj_t* page) {
    s_ui = {};
    s_ui.alive = true;
    s_page.Bind(page, {PollConversationSettings, nullptr, SettingsConversationTab_Reset, 100}, true);

    if (ChatCloudUsesXiaozhiProtocol()) {
        s_ui.known = true;
        s_ui.enabled = ChatCloudLocalTtsEnabled();
    }

    auto* section = SettingsCreateSection(page, LangString_SETTINGS_CONVERSATION_SPEECH_SETTINGS);
    auto* speech = SettingsCreateListGroup(section);
    s_ui.toggle = SettingsCreateToggle(speech, LangString_SETTINGS_CONV_TITLE, OnOptionClicked);

    s_ui.status_lbl = MakeStatusLabel(section);

    auto* cloud = SettingsCreateSection(page, LangString_SETTINGS_CONVERSATION_CLOUD_SERVICE);
    auto* group = SettingsCreateListGroup(cloud);
    const char* provider_names[kChatCloudProviderCount] = {LangString_SETTINGS_CONVERSATION_BAIWEN_AI,
                                                            LangString_SETTINGS_CONVERSATION_XIAOZHI_AI,
                                                            LangString_SETTINGS_CONVERSATION_NETEASE_AI,
                                                            LangString_SETTINGS_CONVERSATION_XIAOZHI_SELFHOST_AI};
    for (int i = 0; i < kChatCloudProviderCount; ++i) {
        s_ui.provider_rows[i] = SettingsCreateListRow(group, provider_names[i], "", OnProviderClicked,
                                                      static_cast<intptr_t>(i), false);
    }
    s_ui.url_row = SettingsCreateListRow(group, LangString_SETTINGS_CONV_XZ_URL_TITLE,
                                         ChatCloudXiaozhiEffectiveOtaUrl().c_str(), OnUrlRowClicked, 0, true);
    s_ui.url_title_lbl = lv_obj_get_child(s_ui.url_row, 0);
    s_ui.url_value_lbl = lv_obj_get_child(s_ui.url_row, 1);
    s_ui.url_hint_lbl = SettingsCreateSectionHint(cloud, LangString_SETTINGS_CONV_XZ_URL_SECTION_HINT);
    s_ui.cloud_status_lbl = MakeStatusLabel(cloud);

    s_ui.person_section = SettingsCreateSection(page, LangString_SETTINGS_TAB_PERSON);
    auto* person_group = SettingsCreateListGroup(s_ui.person_section);
    SettingsCreateListRow(person_group, LangString_SETTINGS_CONV_PERSON_MANAGE, "",
                          [](lv_event_t*) { SettingsOpenPersonTab(); }, 0, true);

    RefreshOptions();
}

void SettingsConversationTab_Reset() {
    CloseUrlKeyboard();
    s_page.Unbind();
    s_request.reset();
    s_ui = {};
}

void SettingsConversationTab_OnActivated() {
    if (!s_ui.alive) {
        return;
    }
    s_request = ConversationSettingsCurrent();
    if (!s_request) {
        s_request = ConversationSettingsQueryTts();
    }
    if (s_request && (s_request->operation == ConversationSettingsOperation::SaveProvider ||
                      s_request->operation == ConversationSettingsOperation::SaveXiaozhiUrl ||
                      s_request->operation == ConversationSettingsOperation::SaveSelfhostUrl)) {
        SetCloudStatus(LangString_SETTINGS_CONV_SAVING_REBOOT);
    } else {
        SetStatus(s_request ? LangString_SETTINGS_CONV_CONNECTING : LangString_SETTINGS_CONV_BUSY);
    }
    RefreshOptions();
}
