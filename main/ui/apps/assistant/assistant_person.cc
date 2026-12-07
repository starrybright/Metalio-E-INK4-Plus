#include <cstdio>
#include <string>
#include <lvgl.h>
#include "ui/apps/assistant/assistant_person.h"
#include "assets/lang_config.h"
#include "business/conversation/conversation_controller.h"
#include "business/conversation/person_store.h"
#include "ui/apps/assistant/assistant_flow.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/person_marker.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"

static lv_obj_t* s_strip = nullptr;
static lv_obj_t* s_strip_dot = nullptr;
static lv_obj_t* s_strip_name = nullptr;
static lv_obj_t* s_picker_mask = nullptr;
static lv_timer_t* s_picker_timer = nullptr;
static UiModal s_picker_modal;
static bool s_entry_pending = false;   // 進對話選人中，工作階段尚未啟動
static bool s_entry_hold = false;      // 進對話時的 hold-through 聆聽參數
static bool s_session_started = false;

static void ClosePicker();
static void RefreshStrip();

static std::string CurrentDisplayName(const PersonStoreCore& core, const std::string& current_id) {
    if (current_id == kPersonGuestId) {
        return LangString_PERSON_GUEST_NAME;
    }
    if (const auto* person = core.Find(current_id)) {
        return person->name;
    }
    return LangString_PERSON_DEFAULT_NAME;
}

static void RefreshStrip() {
    if (s_strip == nullptr || !lv_obj_is_valid(s_strip)) {
        return;
    }
    const auto core = PersonStore::GetInstance().Snapshot();
    const std::string current = PersonStore::GetInstance().CurrentPersonId();
    if (s_strip_name != nullptr) {
        lv_label_set_text(s_strip_name, CurrentDisplayName(core, current).c_str());
    }
    if (s_strip_dot != nullptr) {
        const auto* person = core.Find(current);
        if (person != nullptr) {
            lv_obj_set_style_bg_color(s_strip_dot, PersonMarkerColor(person->color), 0);
            lv_obj_clear_flag(s_strip_dot, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_strip_dot, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void StartDeferredSession() {
    if (!s_entry_pending) {
        return;
    }
    s_entry_pending = false;
    s_session_started = true;
    ConversationController::GetInstance().StartSession(s_entry_hold);
}

/** @brief 選人完成：進對話延遲啟動，或工作中切換人員並重建工作階段 */
static void PickPerson(const std::string& person_id) {
    const std::string before = PersonStore::GetInstance().CurrentPersonId();
    const std::string resolved = PersonStore::GetInstance().SelectCurrent(person_id);
    ClosePicker();
    RefreshStrip();
    if (s_entry_pending) {
        StartDeferredSession();
        return;
    }
    if (s_session_started && resolved != before) {
        Assistant_ClearSession();
        ConversationController::GetInstance().SwitchPerson(person_id);
        const auto core = PersonStore::GetInstance().Snapshot();
        char message[96];
        std::snprintf(message, sizeof(message), LangString_PERSON_SWITCHED_FMT,
                      CurrentDisplayName(core, resolved).c_str());
        ScreenShowToast(message);
    }
}

static void OnPickerTimeout(lv_timer_t*) {
    s_picker_timer = nullptr;
    if (s_entry_pending) {
        // 逾時未選：以預設人員進入對話。
        PickPerson("");
    } else {
        ClosePicker();
    }
}

static void ClosePicker() {
    if (s_picker_timer != nullptr) {
        lv_timer_delete(s_picker_timer);
        s_picker_timer = nullptr;
    }
    if (s_picker_mask != nullptr) {
        lv_obj_delete(s_picker_mask);
    }
}

static void StripContainer(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

static void OpenPicker() {
    if (s_picker_mask != nullptr || s_strip == nullptr) {
        return;
    }
    const auto core = PersonStore::GetInstance().Snapshot();
    const std::string current = PersonStore::GetInstance().CurrentPersonId();
    auto* mask = lv_obj_create(lv_screen_active());
    s_picker_mask = mask;
    s_picker_modal.Bind(mask, [](void*) {
        // 返回鍵取消：進對話延遲狀態視同逾時（以預設進入），工作中則不變更。
        if (s_entry_pending) {
            PickPerson("");
        } else {
            ClosePicker();
        }
    });
    StripContainer(mask);
    lv_obj_set_size(mask, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t* e) {
            if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
                if (s_entry_pending) {
                    PickPerson("");
                } else {
                    ClosePicker();
                }
            }
        },
        LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(mask, [](lv_event_t*) { s_picker_mask = nullptr; }, LV_EVENT_DELETE, nullptr);

    auto* card = lv_obj_create(mask);
    StripContainer(card);
    lv_obj_set_width(card, LV_HOR_RES - UiSx(80));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, UiSx(20), 0);
    lv_obj_set_style_pad_row(card, UiSy(14), 0);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, kScreenBorderW, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_radius(card, kScreenOptionRadius, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_center(card);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);

    auto* title = lv_label_create(card);
    lv_label_set_text(title, LangString_PERSON_PICKER_TITLE);
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    if (s_entry_pending) {
        auto* hint = lv_label_create(card);
        lv_label_set_text(hint, LangString_PERSON_PICKER_TIMEOUT_HINT);
        lv_obj_set_width(hint, lv_pct(100));
        lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(hint, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
    }

    if (core.Persons().empty()) {
        auto* hint = lv_label_create(card);
        lv_label_set_text(hint, LangString_PERSON_NONE_HINT);
        lv_obj_set_width(hint, lv_pct(100));
        lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(hint, UiFont(), 0);
        lv_obj_set_style_text_color(hint, UiColorForeground(), 0);
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);
    }

    for (size_t i = 0; i < core.Persons().size(); ++i) {
        const auto& person = core.Persons()[i];
        const bool is_current = current == person.id;
        auto* btn = lv_obj_create(card);
        lv_obj_remove_style_all(btn);
        lv_obj_set_size(btn, lv_pct(100), kScreenOptionH);
        lv_obj_set_style_pad_hor(btn, kScreenOptionPad, 0);
        lv_obj_set_style_radius(btn, kScreenOptionRadius, 0);
        lv_obj_set_style_border_width(btn, kScreenBorderW, 0);
        lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(btn, is_current ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(btn, UiSx(10), 0);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(
            btn,
            [](lv_event_t* e) {
                const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
                const auto core = PersonStore::GetInstance().Snapshot();
                if (index >= 0 && index < static_cast<int>(core.Persons().size())) {
                    PickPerson(core.Persons()[index].id);
                }
            },
            LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        auto* dot = PersonMarkerCreate(btn, person.color);
        if (is_current) {
            lv_obj_set_style_border_color(dot, UiColorBackground(), 0);
        }
        auto* name = lv_label_create(btn);
        lv_label_set_text(name, person.name.c_str());
        lv_obj_set_style_text_font(name, UiFont(), 0);
        lv_obj_set_style_text_color(name, is_current ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_set_width(name, 0);
        lv_obj_set_flex_grow(name, 1);
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
        if (is_current) {
            auto* badge = lv_label_create(btn);
            lv_label_set_text(badge, LangString_PERSON_PICKER_CURRENT);
            lv_obj_set_style_text_font(badge, UiFont(UiFontRole::Caption), 0);
            lv_obj_set_style_text_color(badge, UiColorBackground(), 0);
            lv_obj_clear_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        }
    }

    if (core.GuestEnabled()) {
        const bool is_current = current == kPersonGuestId;
        auto* btn = lv_obj_create(card);
        lv_obj_remove_style_all(btn);
        lv_obj_set_size(btn, lv_pct(100), kScreenOptionH);
        lv_obj_set_style_pad_hor(btn, kScreenOptionPad, 0);
        lv_obj_set_style_radius(btn, kScreenOptionRadius, 0);
        lv_obj_set_style_border_width(btn, kScreenBorderW, 0);
        lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(btn, is_current ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(btn, [](lv_event_t*) { PickPerson(kPersonGuestId); }, LV_EVENT_CLICKED, nullptr);
        auto* name = lv_label_create(btn);
        lv_label_set_text(name, LangString_PERSON_GUEST_NAME);
        lv_obj_set_style_text_font(name, UiFont(), 0);
        lv_obj_set_style_text_color(name, is_current ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, UiSx(10), 0);
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
    }

    auto* cancel = lv_obj_create(card);
    lv_obj_remove_style_all(cancel);
    lv_obj_set_size(cancel, lv_pct(100), kScreenOptionH);
    lv_obj_set_style_pad_hor(cancel, kScreenOptionPad, 0);
    lv_obj_clear_flag(cancel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(cancel, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(cancel);
    lv_obj_add_event_cb(
        cancel,
        [](lv_event_t*) {
            if (s_entry_pending) {
                PickPerson("");
            } else {
                ClosePicker();
            }
        },
        LV_EVENT_CLICKED, nullptr);
    auto* cancel_label = lv_label_create(cancel);
    lv_label_set_text(cancel_label, LangString_COMMON_CANCEL);
    lv_obj_set_style_text_font(cancel_label, UiFont(), 0);
    lv_obj_center(cancel_label);
    lv_obj_clear_flag(cancel_label, LV_OBJ_FLAG_CLICKABLE);
    ScreenStyleSelectable(cancel, cancel_label, false);

    if (s_entry_pending) {
        s_picker_timer = lv_timer_create(OnPickerTimeout, 15000, nullptr);
        lv_timer_set_repeat_count(s_picker_timer, 1);
    }
}

void AssistantPerson_BuildStrip(lv_obj_t* scr, lv_coord_t header_h) {
    s_strip = lv_obj_create(scr);
    lv_obj_remove_style_all(s_strip);
    lv_obj_set_size(s_strip, LV_HOR_RES, kAssistantPersonStripH);
    lv_obj_set_pos(s_strip, 0, header_h);
    lv_obj_set_style_pad_hor(s_strip, UiSx(16), 0);
    lv_obj_set_style_border_side(s_strip, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(s_strip, 1, 0);
    lv_obj_set_style_border_color(s_strip, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(s_strip, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(s_strip, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(s_strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_strip, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_strip, UiSx(10), 0);
    lv_obj_clear_flag(s_strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_strip, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(s_strip);
    lv_obj_add_event_cb(s_strip, [](lv_event_t*) { OpenPicker(); }, LV_EVENT_CLICKED, nullptr);

    s_strip_dot = PersonMarkerCreate(s_strip, 0);
    s_strip_name = lv_label_create(s_strip);
    lv_obj_set_style_text_font(s_strip_name, UiFont(), 0);
    lv_obj_set_style_text_color(s_strip_name, UiColorForeground(), 0);
    lv_obj_set_width(s_strip_name, 0);
    lv_obj_set_flex_grow(s_strip_name, 1);
    lv_label_set_long_mode(s_strip_name, LV_LABEL_LONG_DOT);
    lv_obj_clear_flag(s_strip_name, LV_OBJ_FLAG_CLICKABLE);
    auto* switch_label = lv_label_create(s_strip);
    lv_label_set_text_fmt(switch_label, "%s ›", LangString_PERSON_STRIP_SWITCH);
    lv_obj_set_style_text_font(switch_label, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(switch_label, UiColorForeground(), 0);
    lv_obj_clear_flag(switch_label, LV_OBJ_FLAG_CLICKABLE);
    RefreshStrip();
}

void AssistantPerson_OnScreenLoaded(bool hold_through) {
    s_session_started = false;
    PersonStore::GetInstance().BeginEntry();
    RefreshStrip();
    const auto core = PersonStore::GetInstance().Snapshot();
    if (core.NeedsEntryPicker()) {
        s_entry_pending = true;
        s_entry_hold = hold_through;
        OpenPicker();
        return;
    }
    s_entry_pending = false;
    s_session_started = true;
    ConversationController::GetInstance().StartSession(hold_through);
}

void AssistantPerson_OnScreenUnloaded() {
    ClosePicker();
    s_entry_pending = false;
    s_session_started = false;
    s_strip = nullptr;
    s_strip_dot = nullptr;
    s_strip_name = nullptr;
}
