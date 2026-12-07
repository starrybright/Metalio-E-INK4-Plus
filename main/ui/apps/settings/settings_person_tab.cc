#include <cstdio>
#include <cstring>
#include <string>
#include <lvgl.h>
#include "ui/apps/settings/settings_person_tab.h"
#include "assets/lang_config.h"
#include "business/conversation/memory_service.h"
#include "business/conversation/person_store.h"
#include "ui/apps/settings/settings_common.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/person_marker.h"
#include "ui/common/widgets/pin_pad.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"
#include "ui/common/widgets/screen_keyboard.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"

static lv_obj_t* s_page = nullptr;
static lv_obj_t* s_status_lbl = nullptr;
static lv_obj_t* s_modal_mask = nullptr;
static UiModal s_modal;
static std::string s_selected_id;  // 動作對話方塊目前人員
static char s_name_buf[64] = {};
static bool s_name_is_new = false;
static lv_obj_t* s_name_hint = nullptr;
static lv_obj_t* s_name_input = nullptr;
static lv_obj_t* s_name_box = nullptr;
static lv_obj_t* s_pin_pad = nullptr;
static std::string s_pin_first_entry;
static PinAttemptTracker s_pin_attempts;
static unsigned int s_memory_generation = 0;
static MemoryRequest s_memory_request;
static lv_timer_t* s_memory_timer = nullptr;
static int s_memory_ticks = 0;
static lv_obj_t* s_memory_body = nullptr;
static std::string s_memory_person_id;
static bool s_memory_is_clear = false;

static void StopMemoryPoll() {
    if (s_memory_timer != nullptr) {
        lv_timer_delete(s_memory_timer);
        s_memory_timer = nullptr;
    }
    s_memory_request.reset();
    s_memory_body = nullptr;
}

static void Rebuild();
static void CloseModal();

static void SetStatus(const char* text) {
    if (s_status_lbl == nullptr) {
        return;
    }
    lv_label_set_text(s_status_lbl, text != nullptr ? text : "");
    if (text != nullptr && text[0] != '\0') {
        lv_obj_clear_flag(s_status_lbl, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_status_lbl, LV_OBJ_FLAG_HIDDEN);
    }
}

static bool SaveCore(const PersonStoreCore& core) {
    const bool ok = PersonStore::GetInstance().Save(core);
    SetStatus(ok ? "" : LangString_PERSON_SAVE_FAIL);
    return ok;
}

static void StripContainer(lv_obj_t* obj) {
    lv_obj_remove_style_all(obj);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t* MakeButton(lv_obj_t* parent, const char* label, lv_event_cb_t callback, intptr_t data = 0) {
    auto* btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_height(btn, kScreenOptionH);
    lv_obj_set_style_pad_hor(btn, kScreenOptionPad, 0);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    HapticAttachClick(btn);
    lv_obj_add_event_cb(btn, callback, LV_EVENT_CLICKED, reinterpret_cast<void*>(data));
    auto* lbl = lv_label_create(btn);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_font(lbl, UiFont(), 0);
    lv_obj_center(lbl);
    lv_obj_clear_flag(lbl, LV_OBJ_FLAG_CLICKABLE);
    ScreenStyleSelectable(btn, lbl, false);
    return btn;
}

static void CloseModal() {
    if (s_modal_mask != nullptr) {
        lv_obj_delete(s_modal_mask);  // DELETE 回呼清除指標
    }
}

/** @brief 建立置中卡片對話方塊，回傳卡片容器供呼叫端填內容 */
static lv_obj_t* OpenCard(const char* title) {
    CloseModal();
    auto* mask = lv_obj_create(lv_screen_active());
    s_modal_mask = mask;
    s_modal.Bind(mask, [](void*) { CloseModal(); });
    StripContainer(mask);
    lv_obj_set_size(mask, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t* e) {
            if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
                CloseModal();
            }
        },
        LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t*) {
            s_modal_mask = nullptr;
            s_name_hint = s_name_input = s_name_box = nullptr;
            s_pin_pad = nullptr;
            ++s_memory_generation;
            StopMemoryPoll();
        },
        LV_EVENT_DELETE, nullptr);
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
    if (title != nullptr && title[0] != '\0') {
        auto* label = lv_label_create(card);
        lv_label_set_text(label, title);
        lv_obj_set_width(label, lv_pct(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(label, UiFont(UiFontRole::Emphasis), 0);
        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
        lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    }
    return card;
}

static void AddPersonDot(lv_obj_t* row, int marker) {
    auto* dot = PersonMarkerCreate(row, marker);
    lv_obj_move_to_index(dot, 0);
}

// ---------- 人員動作 ----------

static void OpenNameEditor(bool is_new);
static void OpenMarkerPicker();
static void OpenDeleteConfirm();
static void OpenPinSetFlow();
static void OpenPinRemoveFlow();
static void OpenMemoryView();
static void OpenMemoryClearConfirm();

static void OnActionClicked(lv_event_t* event) {
    const int action = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    auto core = PersonStore::GetInstance().Snapshot();
    switch (action) {
        case 0:  // 設為預設對話
            core.SetDefault(s_selected_id);
            SaveCore(core);
            CloseModal();
            Rebuild();
            break;
        case 1:  // 改名
            OpenNameEditor(false);
            break;
        case 2:  // 更換標記
            OpenMarkerPicker();
            break;
        case 3:  // 刪除人員
            OpenDeleteConfirm();
            break;
        case 5:  // 設定/變更 PIN
            OpenPinSetFlow();
            break;
        case 6:  // 移除 PIN
            OpenPinRemoveFlow();
            break;
        case 7:  // 查看記憶
            OpenMemoryView();
            break;
        case 8:  // 清除記憶
            OpenMemoryClearConfirm();
            break;
        default:
            CloseModal();
            break;
    }
}

static void OpenPersonActions(const std::string& person_id) {
    const auto core = PersonStore::GetInstance().Snapshot();
    const auto* person = core.Find(person_id);
    if (person == nullptr) {
        return;
    }
    s_selected_id = person_id;
    auto* card = OpenCard(person->name.c_str());
    if (core.DefaultId() != person_id) {
        MakeButton(card, LangString_PERSON_ACTION_SET_DEFAULT, OnActionClicked, 0);
    }
    MakeButton(card, LangString_PERSON_ACTION_RENAME, OnActionClicked, 1);
    MakeButton(card, LangString_PERSON_ACTION_COLOR, OnActionClicked, 2);
    MakeButton(card, core.HasPin(person_id) ? LangString_PERSON_PIN_CHANGE : LangString_PERSON_PIN_SET,
               OnActionClicked, 5);
    if (core.HasPin(person_id)) {
        MakeButton(card, LangString_PERSON_PIN_REMOVE, OnActionClicked, 6);
    }
    MakeButton(card, LangString_PERSON_MEMORY_VIEW, OnActionClicked, 7);
    MakeButton(card, LangString_PERSON_MEMORY_CLEAR, OnActionClicked, 8);
    MakeButton(card, LangString_PERSON_ACTION_DELETE, OnActionClicked, 3);
    MakeButton(card, LangString_COMMON_CANCEL, OnActionClicked, 4);
    for (uint32_t i = 1; i < lv_obj_get_child_count(card); ++i) {
        lv_obj_set_width(lv_obj_get_child(card, i), lv_pct(100));
    }
}

// ---------- 標記挑選 ----------

static void OnMarkerPicked(lv_event_t* event) {
    const int marker = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    auto core = PersonStore::GetInstance().Snapshot();
    if (core.SetMarker(s_selected_id, marker)) {
        SaveCore(core);
    }
    CloseModal();
    Rebuild();
}

static void OpenMarkerPicker() {
    const auto core = PersonStore::GetInstance().Snapshot();
    const auto* person = core.Find(s_selected_id);
    if (person == nullptr) {
        return;
    }
    const int current = ClampPersonMarker(person->marker);
    auto* card = OpenCard(LangString_PERSON_ACTION_COLOR);
    auto* grid = lv_obj_create(card);
    StripContainer(grid);
    lv_obj_set_width(grid, lv_pct(100));
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(grid, UiSx(10), 0);
    lv_obj_set_style_pad_row(grid, UiSy(10), 0);
    for (int i = 0; i < kPersonMarkerCount; ++i) {
        auto* cell = lv_obj_create(grid);
        lv_obj_remove_style_all(cell);
        lv_obj_set_size(cell, UiSx(88), UiSy(84));
        lv_obj_set_style_bg_color(cell, UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(cell, UiColorForeground(), 0);
        lv_obj_set_style_border_width(cell, i == current ? UiSx(3) : UiSx(1), 0);
        lv_obj_set_style_radius(cell, kScreenOptionRadius, 0);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(cell, UiSy(6), 0);
        lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        HapticAttachClick(cell);
        lv_obj_add_event_cb(cell, OnMarkerPicked, LV_EVENT_CLICKED, reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        PersonMarkerCreate(cell, i);
        auto* label = lv_label_create(cell);
        lv_label_set_text(label, PersonMarkerName(i));
        lv_obj_set_style_text_font(label, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(label, UiColorForeground(), 0);
        lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE);
    }
    MakeButton(card, LangString_COMMON_CANCEL, OnActionClicked, 4);
    lv_obj_set_width(lv_obj_get_child(card, lv_obj_get_child_count(card) - 1), lv_pct(100));
}

// ---------- PIN 設定/變更/移除 ----------

static void OpenPinStage(const char* title, std::function<void(const std::string&)> on_complete) {
    auto* card = OpenCard(nullptr);
    PinPadConfig config;
    config.title = title;
    config.hint = LangString_PERSON_PIN_HINT;
    config.on_complete = std::move(on_complete);
    config.on_cancel = []() { CloseModal(); };
    s_pin_pad = PinPadCreate(card, std::move(config));
}

static void OpenPinNewStage(bool confirm_stage) {
    OpenPinStage(confirm_stage ? LangString_PERSON_PIN_CONFIRM_TITLE : LangString_PERSON_PIN_NEW_TITLE,
                 [confirm_stage](const std::string& pin) {
                     if (!confirm_stage) {
                         s_pin_first_entry = pin;
                         OpenPinNewStage(true);
                         return;
                     }
                     if (pin != s_pin_first_entry) {
                         s_pin_first_entry.clear();
                         OpenPinNewStage(false);
                         if (s_pin_pad != nullptr) {
                             PinPadSetError(s_pin_pad, LangString_PERSON_PIN_MISMATCH);
                         }
                         return;
                     }
                     s_pin_first_entry.clear();
                     auto core = PersonStore::GetInstance().Snapshot();
                     if (core.SetPin(s_selected_id, pin)) {
                         SaveCore(core);
                         SetStatus(LangString_PERSON_PIN_SET_DONE);
                     }
                     CloseModal();
                     Rebuild();
                 });
}

static void OpenPinSetFlow() {
    const auto core = PersonStore::GetInstance().Snapshot();
    s_pin_first_entry.clear();
    s_pin_attempts.Reset();
    if (!core.HasPin(s_selected_id)) {
        OpenPinNewStage(false);
        return;
    }
    // 變更 PIN：先驗證目前 PIN。
    OpenPinStage(LangString_PERSON_PIN_OLD_TITLE, [](const std::string& pin) {
        const auto core = PersonStore::GetInstance().Snapshot();
        if (core.VerifyPin(s_selected_id, pin)) {
            OpenPinNewStage(false);
            return;
        }
        if (s_pin_attempts.RegisterFailure()) {
            CloseModal();
            SetStatus(LangString_PERSON_PIN_TOO_MANY);
            return;
        }
        if (s_pin_pad != nullptr) {
            PinPadSetError(s_pin_pad, LangString_PERSON_PIN_WRONG);
        }
    });
}

static void OpenPinRemoveConfirm() {
    const auto core = PersonStore::GetInstance().Snapshot();
    const auto* person = core.Find(s_selected_id);
    if (person == nullptr) {
        CloseModal();
        return;
    }
    auto* card = OpenCard(nullptr);
    auto* message = lv_label_create(card);
    lv_label_set_text_fmt(message, LangString_PERSON_PIN_REMOVE_CONFIRM_FMT, person->name.c_str());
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
    auto* cancel = MakeButton(row, LangString_COMMON_CANCEL, [](lv_event_t*) { CloseModal(); });
    auto* confirm = MakeButton(row, LangString_PERSON_PIN_REMOVE, [](lv_event_t*) {
        auto core = PersonStore::GetInstance().Snapshot();
        core.ClearPin(s_selected_id);
        SaveCore(core);
        SetStatus(LangString_PERSON_PIN_REMOVED);
        CloseModal();
        Rebuild();
    });
    for (auto* button : {cancel, confirm}) {
        lv_obj_set_width(button, 0);
        lv_obj_set_flex_grow(button, 1);
    }
}

static void OpenPinRemoveFlow() {
    s_pin_attempts.Reset();
    OpenPinStage(LangString_PERSON_PIN_OLD_TITLE, [](const std::string& pin) {
        const auto core = PersonStore::GetInstance().Snapshot();
        if (core.VerifyPin(s_selected_id, pin)) {
            OpenPinRemoveConfirm();
            return;
        }
        if (s_pin_attempts.RegisterFailure()) {
            CloseModal();
            SetStatus(LangString_PERSON_PIN_TOO_MANY);
            return;
        }
        if (s_pin_pad != nullptr) {
            PinPadSetError(s_pin_pad, LangString_PERSON_PIN_WRONG);
        }
    });
}

// ---------- 記憶查看/清除 ----------

static void OnMemoryPoll(lv_timer_t*);

/** @brief 目前選取身分的顯示名（人員或預設對話）；無效回傳空字串 */
static std::string SelectedDisplayName(const PersonStoreCore& core) {
    if (s_selected_id == kPersonDefaultId) {
        return LangString_PERSON_DEFAULT_NAME;
    }
    const auto* person = core.Find(s_selected_id);
    return person != nullptr ? person->name : "";
}

static void OpenMemoryView() {
    const auto core = PersonStore::GetInstance().Snapshot();
    const std::string name = SelectedDisplayName(core);
    if (name.empty()) {
        return;
    }
    char title[128];
    std::snprintf(title, sizeof(title), LangString_PERSON_MEMORY_TITLE_FMT, name.c_str());
    auto* card = OpenCard(title);
    auto* body_box = lv_obj_create(card);
    StripContainer(body_box);
    lv_obj_set_size(body_box, lv_pct(100), UiSy(520));
    lv_obj_set_style_border_width(body_box, kScreenBorderW, 0);
    lv_obj_set_style_border_color(body_box, UiColorForeground(), 0);
    lv_obj_set_style_pad_all(body_box, UiSx(12), 0);
    auto* body = lv_label_create(body_box);
    lv_label_set_text(body, LangString_PERSON_MEMORY_LOADING);
    lv_obj_set_width(body, lv_pct(100));
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(body, UiFont(), 0);
    lv_obj_set_style_text_color(body, UiColorForeground(), 0);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_CLICKABLE);
    auto* close = MakeButton(card, LangString_COMMON_CANCEL, [](lv_event_t*) { CloseModal(); });
    lv_obj_set_width(close, lv_pct(100));

    ++s_memory_generation;
    s_memory_person_id = s_selected_id;
    s_memory_is_clear = false;
    s_memory_body = body;
    s_memory_request = MemoryFetchSubmit(s_memory_person_id);
    if (s_memory_request == nullptr) {
        lv_label_set_text(body, LangString_PERSON_MEMORY_OFFLINE);
        return;
    }
    s_memory_ticks = 0;
    s_memory_timer = lv_timer_create(OnMemoryPoll, 200, nullptr);
}

static void OnMemoryPoll(lv_timer_t*) {
    if (s_memory_request == nullptr || s_modal_mask == nullptr) {
        StopMemoryPoll();
        return;
    }
    if (!s_memory_request->completed.load(std::memory_order_acquire)) {
        if (++s_memory_ticks > 100) {  // 約 20 秒放棄
            const bool is_clear = s_memory_is_clear;
            lv_obj_t* body = s_memory_body;
            StopMemoryPoll();
            if (is_clear) {
                SetStatus(LangString_PERSON_MEMORY_OFFLINE);
                CloseModal();
            } else if (body != nullptr && lv_obj_is_valid(body)) {
                lv_label_set_text(body, LangString_PERSON_MEMORY_OFFLINE);
            }
        }
        return;
    }
    const auto request = s_memory_request;
    const bool is_clear = s_memory_is_clear;
    lv_obj_t* body = s_memory_body;
    StopMemoryPoll();
    if (is_clear) {
        if (request->ok) {
            SetStatus(LangString_PERSON_MEMORY_CLEARED);
            CloseModal();
            Rebuild();
        } else {
            SetStatus(LangString_PERSON_MEMORY_OFFLINE);
            CloseModal();
        }
        return;
    }
    if (body == nullptr || !lv_obj_is_valid(body)) {
        return;
    }
    if (!request->ok) {
        lv_label_set_text(body, LangString_PERSON_MEMORY_OFFLINE);
        return;
    }
    if (!request->info.found) {
        lv_label_set_text(body, LangString_PERSON_MEMORY_EMPTY);
        return;
    }
    std::string text;
    if (!request->info.last_topic.empty()) {
        char topic[192];
        std::snprintf(topic, sizeof(topic), LangString_PERSON_MEMORY_LAST_TOPIC_FMT,
                      request->info.last_topic.c_str());
        text += topic;
        text += "\n\n";
    }
    text += request->info.summary;
    lv_label_set_text(body, text.c_str());
}

static void OpenMemoryClearConfirm() {
    const auto core = PersonStore::GetInstance().Snapshot();
    const std::string name = SelectedDisplayName(core);
    if (name.empty()) {
        return;
    }
    auto* card = OpenCard(nullptr);
    auto* message = lv_label_create(card);
    lv_label_set_text_fmt(message, LangString_PERSON_MEMORY_CLEAR_CONFIRM_FMT, name.c_str());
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
    auto* cancel = MakeButton(row, LangString_COMMON_CANCEL, [](lv_event_t*) { CloseModal(); });
    auto* confirm = MakeButton(row, LangString_PERSON_MEMORY_CLEAR, [](lv_event_t*) {
        ++s_memory_generation;
        s_memory_person_id = s_selected_id;
        s_memory_is_clear = true;
        s_memory_body = nullptr;
        s_memory_request = MemoryClearSubmit(s_memory_person_id);
        if (s_memory_request == nullptr) {
            SetStatus(LangString_PERSON_MEMORY_OFFLINE);
            CloseModal();
            return;
        }
        s_memory_ticks = 0;
        s_memory_timer = lv_timer_create(OnMemoryPoll, 200, nullptr);
    });
    for (auto* button : {cancel, confirm}) {
        lv_obj_set_width(button, 0);
        lv_obj_set_flex_grow(button, 1);
    }
}

static void OpenDeleteConfirm() {
    const auto core = PersonStore::GetInstance().Snapshot();
    const auto* person = core.Find(s_selected_id);
    if (person == nullptr) {
        CloseModal();
        return;
    }
    auto* card = OpenCard(nullptr);
    auto* message = lv_label_create(card);
    lv_label_set_text_fmt(message, LangString_PERSON_DELETE_CONFIRM_FMT, person->name.c_str());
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
    auto* cancel = MakeButton(row, LangString_COMMON_CANCEL, [](lv_event_t*) { CloseModal(); });
    auto* confirm = MakeButton(row, LangString_PERSON_ACTION_DELETE, [](lv_event_t*) {
        auto core = PersonStore::GetInstance().Snapshot();
        core.RemovePerson(s_selected_id);
        SaveCore(core);
        CloseModal();
        Rebuild();
    });
    for (auto* button : {cancel, confirm}) {
        lv_obj_set_width(button, 0);
        lv_obj_set_flex_grow(button, 1);
    }
}

// ---------- 名稱編輯（新增／改名） ----------

static void ConfirmName() {
    if (s_name_input != nullptr) {
        std::snprintf(s_name_buf, sizeof(s_name_buf), "%s", lv_textarea_get_text(s_name_input));
    }
    auto core = PersonStore::GetInstance().Snapshot();
    if (PersonStoreCore::SanitizeName(s_name_buf).empty()) {
        lv_label_set_text(s_name_hint, LangString_PERSON_NAME_EMPTY);
        return;
    }
    if (s_name_is_new) {
        if (core.AddPerson(s_name_buf).empty()) {
            lv_label_set_text(s_name_hint, LangString_PERSON_LIMIT);
            return;
        }
    } else if (!core.RenamePerson(s_selected_id, s_name_buf)) {
        lv_label_set_text(s_name_hint, LangString_PERSON_NAME_EMPTY);
        return;
    }
    SaveCore(core);
    CloseModal();
    Rebuild();
}

static void OpenNameEditor(bool is_new) {
    s_name_is_new = is_new;
    s_name_buf[0] = '\0';
    if (!is_new) {
        const auto core = PersonStore::GetInstance().Snapshot();
        const auto* person = core.Find(s_selected_id);
        if (person == nullptr) {
            return;
        }
        std::snprintf(s_name_buf, sizeof(s_name_buf), "%s", person->name.c_str());
    }
    CloseModal();
    auto* mask = lv_obj_create(lv_screen_active());
    s_modal_mask = mask;
    s_modal.Bind(mask, [](void*) { CloseModal(); });
    StripContainer(mask);
    lv_obj_set_size(mask, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t* e) {
            if (lv_event_get_target(e) == lv_event_get_current_target(e)) {
                CloseModal();
            }
        },
        LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t*) {
            s_modal_mask = nullptr;
            s_name_hint = s_name_input = s_name_box = nullptr;
            s_name_buf[0] = '\0';
        },
        LV_EVENT_DELETE, nullptr);
    auto* panel = lv_obj_create(mask);
    StripContainer(panel);
    lv_obj_set_size(panel, lv_pct(100), ScreenPinyinInputPreferredHeight() + UiSy(210) + kSettingsContentPad * 2);
    lv_obj_align(panel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel, UiColorForeground(), 0);
    lv_obj_set_style_border_width(panel, kScreenBorderW, 0);
    lv_obj_set_style_pad_all(panel, kSettingsContentPad, 0);
    lv_obj_set_style_pad_row(panel, UiSy(8), 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    s_name_hint = lv_label_create(panel);
    lv_label_set_text(s_name_hint, LangString_PERSON_NAME_HINT);
    lv_obj_set_width(s_name_hint, lv_pct(100));
    lv_label_set_long_mode(s_name_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_name_hint, UiFont(), 0);
    lv_obj_set_style_text_color(s_name_hint, UiColorForeground(), 0);
    lv_obj_clear_flag(s_name_hint, LV_OBJ_FLAG_CLICKABLE);
    s_name_box = lv_obj_create(panel);
    StripContainer(s_name_box);
    lv_obj_set_size(s_name_box, lv_pct(100), UiSy(64));
    lv_obj_set_style_border_width(s_name_box, kScreenBorderW, 0);
    lv_obj_set_style_border_color(s_name_box, UiColorForeground(), 0);
    lv_obj_set_style_pad_hor(s_name_box, UiSx(10), 0);
    lv_obj_set_flex_flow(s_name_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_name_box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(s_name_box, LV_OBJ_FLAG_CLICKABLE);
    s_name_input = lv_textarea_create(s_name_box);
    lv_obj_remove_style_all(s_name_input);
    lv_obj_set_width(s_name_input, 0);
    lv_obj_set_height(s_name_input, UiSy(64) - UiSy(12));
    lv_obj_set_flex_grow(s_name_input, 1);
    lv_obj_set_style_text_font(s_name_input, UiFont(), 0);
    lv_obj_set_style_text_color(s_name_input, UiColorForeground(), 0);
    lv_textarea_set_one_line(s_name_input, true);
    lv_textarea_set_max_length(s_name_input, sizeof(s_name_buf) - 1);
    lv_obj_set_scroll_dir(s_name_input, LV_DIR_HOR);
    lv_textarea_set_text(s_name_input, s_name_buf);
    lv_obj_set_style_border_color(s_name_input, UiColorForeground(), LV_PART_CURSOR);
    lv_obj_set_style_border_width(s_name_input, 2, LV_PART_CURSOR);
    lv_obj_set_style_border_side(s_name_input, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR);
    lv_obj_set_style_anim_duration(s_name_input, 0, LV_PART_CURSOR);
    lv_obj_set_style_opa(s_name_input, LV_OPA_COVER, LV_PART_CURSOR);
    lv_obj_clear_flag(s_name_input, LV_OBJ_FLAG_CLICKABLE);
    // 鍵盤卡片浮在面板下半部（候選列＋注音/拼音/英文鍵盤），面板以彈性空白讓位。
    auto* spacer = lv_obj_create(panel);
    StripContainer(spacer);
    lv_obj_set_width(spacer, lv_pct(100));
    lv_obj_set_height(spacer, 0);
    lv_obj_set_flex_grow(spacer, 1);
    lv_obj_clear_flag(spacer, LV_OBJ_FLAG_CLICKABLE);
    auto* keyboard = ScreenPinyinInputCreate(mask, s_name_input, []() { ConfirmName(); });
    if (keyboard == nullptr) {
        CloseModal();
        return;
    }
    lv_obj_add_state(s_name_input, LV_STATE_FOCUSED);
    lv_obj_update_layout(panel);
}

// ---------- 預設對話動作（唯讀身分：僅記憶查看/清除） ----------

static void OpenDefaultConversationActions() {
    s_selected_id = kPersonDefaultId;
    auto* card = OpenCard(LangString_PERSON_DEFAULT_NAME);
    MakeButton(card, LangString_PERSON_MEMORY_VIEW, OnActionClicked, 7);
    MakeButton(card, LangString_PERSON_MEMORY_CLEAR, OnActionClicked, 8);
    MakeButton(card, LangString_COMMON_CANCEL, OnActionClicked, 4);
    for (uint32_t i = 1; i < lv_obj_get_child_count(card); ++i) {
        lv_obj_set_width(lv_obj_get_child(card, i), lv_pct(100));
    }
}

// ---------- 預設人員選擇 ----------

static void OnDefaultPersonClicked(lv_event_t* event) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    auto core = PersonStore::GetInstance().Snapshot();
    if (index >= 0 && index < static_cast<int>(core.Persons().size())) {
        core.SetDefault(core.Persons()[index].id);
        SaveCore(core);
    }
    CloseModal();
    Rebuild();
}

static void OpenDefaultChooser() {
    const auto core = PersonStore::GetInstance().Snapshot();
    auto* card = OpenCard(LangString_PERSON_SECTION_DEFAULT);
    {
        auto* btn = MakeButton(card, LangString_PERSON_DEFAULT_NAME,
                               [](lv_event_t*) {
                                   auto core = PersonStore::GetInstance().Snapshot();
                                   core.SetDefault(kPersonDefaultId);
                                   SaveCore(core);
                                   CloseModal();
                                   Rebuild();
                               });
        lv_obj_set_width(btn, lv_pct(100));
        if (core.DefaultIsConversation()) {
            auto* badge = lv_label_create(btn);
            lv_label_set_text(badge, LangString_PERSON_DEFAULT_BADGE);
            lv_obj_set_style_text_font(badge, UiFont(UiFontRole::Caption), 0);
            lv_obj_align(badge, LV_ALIGN_RIGHT_MID, -UiSx(4), 0);
            lv_obj_clear_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        }
    }
    for (size_t i = 0; i < core.Persons().size(); ++i) {
        const auto& person = core.Persons()[i];
        auto* btn = MakeButton(card, person.name.c_str(), OnDefaultPersonClicked, static_cast<intptr_t>(i));
        lv_obj_set_width(btn, lv_pct(100));
        auto* dot = PersonMarkerCreate(btn, person.marker);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, UiSx(4), 0);
        if (core.DefaultId() == person.id) {
            auto* badge = lv_label_create(btn);
            lv_label_set_text(badge, LangString_PERSON_DEFAULT_BADGE);
            lv_obj_set_style_text_font(badge, UiFont(UiFontRole::Caption), 0);
            lv_obj_align(badge, LV_ALIGN_RIGHT_MID, -UiSx(4), 0);
            lv_obj_clear_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        }
    }
    auto* cancel = MakeButton(card, LangString_COMMON_CANCEL, [](lv_event_t*) { CloseModal(); });
    lv_obj_set_width(cancel, lv_pct(100));
}

// ---------- 主頁面 ----------

static void OnPersonRowClicked(lv_event_t* event) {
    const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    const auto core = PersonStore::GetInstance().Snapshot();
    if (index >= 0 && index < static_cast<int>(core.Persons().size())) {
        OpenPersonActions(core.Persons()[index].id);
    }
}

/** @brief 預設模式：0 固定預設人員、1 每次詢問、2 固定預設對話 */
static void OnModeClicked(lv_event_t* event) {
    const int mode = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
    auto core = PersonStore::GetInstance().Snapshot();
    if (mode == 1) {
        if (core.AskEachTime()) {
            return;
        }
        core.SetAskEachTime(true);
    } else if (mode == 2) {
        if (!core.AskEachTime() && core.DefaultIsConversation()) {
            return;
        }
        core.SetAskEachTime(false);
        core.SetDefault(kPersonDefaultId);
    } else {
        if (!core.AskEachTime() && !core.DefaultIsConversation()) {
            return;
        }
        core.SetAskEachTime(false);
        if (core.DefaultIsConversation()) {
            // 由固定預設對話切回固定人員：先選一位人員（無人員時維持預設對話回退）。
            if (core.Persons().empty()) {
                return;
            }
            SaveCore(core);
            Rebuild();
            OpenDefaultChooser();
            return;
        }
    }
    SaveCore(core);
    Rebuild();
}

static void OnGuestToggleClicked(lv_event_t* event) {
    const bool enabled = lv_obj_has_state(lv_event_get_current_target_obj(event), LV_STATE_CHECKED);
    auto core = PersonStore::GetInstance().Snapshot();
    if (core.GuestEnabled() == enabled) {
        return;
    }
    core.SetGuestEnabled(enabled);
    SaveCore(core);
    Rebuild();
}

static void Rebuild() {
    if (s_page == nullptr || !lv_obj_is_valid(s_page)) {
        return;
    }
    lv_obj_clean(s_page);
    s_status_lbl = nullptr;
    const auto core = PersonStore::GetInstance().Snapshot();

    auto* list_section = SettingsCreateSection(s_page, LangString_PERSON_SECTION_LIST);
    auto* list_group = SettingsCreateListGroup(list_section);
    // 預設對話唯讀列：無標記、不可改名/刪除/PIN，僅記憶查看/清除。
    SettingsCreateListRow(list_group, LangString_PERSON_DEFAULT_NAME,
                          core.DefaultIsConversation() ? LangString_PERSON_DEFAULT_BADGE : "",
                          [](lv_event_t*) { OpenDefaultConversationActions(); }, 0, true);
    for (size_t i = 0; i < core.Persons().size(); ++i) {
        const auto& person = core.Persons()[i];
        const bool is_default = core.DefaultId() == person.id;
        auto* row = SettingsCreateListRow(list_group, person.name.c_str(),
                                          is_default ? LangString_PERSON_DEFAULT_BADGE : "", OnPersonRowClicked,
                                          static_cast<intptr_t>(i), true);
        AddPersonDot(row, person.marker);
    }
    SettingsCreateListRow(list_group, LangString_PERSON_ADD, "", [](lv_event_t*) { OpenNameEditor(true); }, 0, true);
    s_status_lbl = lv_label_create(list_section);
    lv_label_set_text(s_status_lbl, "");
    lv_obj_add_flag(s_status_lbl, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_width(s_status_lbl, lv_pct(100));
    lv_label_set_long_mode(s_status_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_status_lbl, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(s_status_lbl, UiColorForeground(), 0);
    lv_obj_clear_flag(s_status_lbl, LV_OBJ_FLAG_CLICKABLE);

    auto* default_section = SettingsCreateSection(s_page, LangString_PERSON_SECTION_DEFAULT);
    auto* default_group = SettingsCreateListGroup(default_section);
    auto* fixed_row = SettingsCreateListRow(default_group, LangString_PERSON_MODE_FIXED, "", OnModeClicked, 0, false);
    SettingsSetListRowCurrent(fixed_row, !core.AskEachTime() && !core.DefaultIsConversation());
    auto* fixed_default_row =
        SettingsCreateListRow(default_group, LangString_PERSON_MODE_FIXED_DEFAULT, "", OnModeClicked, 2, false);
    SettingsSetListRowCurrent(fixed_default_row, !core.AskEachTime() && core.DefaultIsConversation());
    auto* ask_row = SettingsCreateListRow(default_group, LangString_PERSON_MODE_ASK, "", OnModeClicked, 1, false);
    SettingsSetListRowCurrent(ask_row, core.AskEachTime());
    const auto* default_person = core.Find(core.DefaultId());
    SettingsCreateListRow(default_group, LangString_PERSON_DEFAULT_NAME,
                          core.DefaultIsConversation() ? LangString_PERSON_DEFAULT_NAME
                          : default_person != nullptr  ? default_person->name.c_str()
                                                       : "-",
                          [](lv_event_t*) { OpenDefaultChooser(); }, 0, true);

    auto* guest_section = SettingsCreateSection(s_page, LangString_PERSON_SECTION_GUEST);
    auto* guest_group = SettingsCreateListGroup(guest_section);
    auto* toggle = SettingsCreateToggle(guest_group, LangString_PERSON_GUEST_TOGGLE, OnGuestToggleClicked);
    lv_obj_set_state(toggle, LV_STATE_CHECKED, core.GuestEnabled());
    SettingsCreateSectionHint(guest_section, LangString_PERSON_GUEST_HINT);
    SettingsCreateSectionHint(s_page, LangString_PERSON_SETTINGS_HINT);
}

void SettingsPersonTab_Build(lv_obj_t* page) {
    s_page = page;
    Rebuild();
}

void SettingsPersonTab_Reset() {
    CloseModal();
    s_page = nullptr;
    s_status_lbl = nullptr;
    s_selected_id.clear();
}
