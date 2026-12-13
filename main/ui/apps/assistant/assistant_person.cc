#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include <lvgl.h>
#include "ui/apps/assistant/assistant_person.h"
#include "assets/lang_config.h"
#include "ui/apps/assistant/assistant_screen_priv.h"
#include "ui/apps/assistant/assistant_snapshot_core.h"
#include "business/conversation/chat_cloud.h"
#include "business/conversation/conversation_controller.h"
#include "business/conversation/memory_service.h"
#include "business/conversation/person_store.h"
#include "ui/apps/assistant/assistant_flow.h"
#include "ui/apps/book/reader/book_voice_bridge.h"  // S4 回書標記；脈絡卡人員一致性
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/modal.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/widgets/person_marker.h"
#include "ui/common/widgets/pin_pad.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_options.h"
#include "ui/common/widgets/screen_text.h"

static lv_obj_t* s_strip = nullptr;
static lv_obj_t* s_strip_dot = nullptr;
static lv_obj_t* s_strip_name = nullptr;
static lv_obj_t* s_strip_switch = nullptr;
static lv_obj_t* s_strip_hint = nullptr;
static lv_obj_t* s_picker_mask = nullptr;
static lv_timer_t* s_picker_timer = nullptr;
static UiModal s_picker_modal;
static lv_obj_t* s_pin_mask = nullptr;
static lv_obj_t* s_pin_pad = nullptr;
static UiModal s_pin_modal;
static std::string s_pin_person_id;
static PinAttemptTracker s_pin_attempts;
static std::string s_verified_id;  // 本次進入已通過 PIN 驗證的人員（切換後需重新驗證）
static std::vector<std::pair<std::string, lv_obj_t*>> s_topic_labels;
static unsigned int s_picker_generation = 0;
static MemoryRequest s_topics_request;
static lv_timer_t* s_topics_timer = nullptr;
static int s_topics_ticks = 0;
static bool s_entry_pending = false;   // 進對話選人中，工作階段尚未啟動
static bool s_entry_hold = false;      // 進對話時的 hold-through 聆聽參數
static bool s_session_started = false;

// 各人對話內容快照（RAM/PSRAM，不落盤）：切換/離開時保存、進入/切回時還原。
// pages 由 flow 重建，故快照只存 flow 與頁面位置；訪客內容不保存。
struct PersonContentSnapshot {
    FlowList flow;
    int page_index = 0;
    int pin_flow_idx = -1;
    bool has_a2ui_content = false;
};
static PersonSnapshotStore<PersonContentSnapshot> s_snapshots;
static std::string s_snapshot_owner;   // 目前 layout 內容所屬人員（空=未定/無內容歸屬）
static int s_snapshot_clear_suppress = 0;  // 保存流程內部呼叫 ClearSession 時抑制丟棄

static void ClosePicker();
static void ClosePin();
static void OpenPicker();
static void OpenPinFor(const std::string& person_id);
static void PickPerson(const std::string& person_id);
static void RefreshStrip();
static void StripContainer(lv_obj_t* obj);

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
            PersonMarkerSetIndex(s_strip_dot, person->marker);
            lv_obj_clear_flag(s_strip_dot, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_strip_dot, LV_OBJ_FLAG_HIDDEN);
        }
    }
    // 無人員時隱藏切換入口（選人層只剩訪客，屬誤觸陷阱），改顯示新增提示且不可點。
    const bool switch_visible = PersonStripSwitchVisible(core.Persons().size());
    if (s_strip_switch != nullptr) {
        if (switch_visible) {
            lv_obj_clear_flag(s_strip_switch, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_strip_switch, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (s_strip_hint != nullptr) {
        if (switch_visible) {
            lv_obj_add_flag(s_strip_hint, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_strip_hint, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (switch_visible) {
        lv_obj_add_flag(s_strip, LV_OBJ_FLAG_CLICKABLE);
    } else {
        lv_obj_clear_flag(s_strip, LV_OBJ_FLAG_CLICKABLE);
    }
}

/** @brief 保存目前 layout 內容為其所屬人員的快照（訪客/無歸屬不保存），並清空畫面狀態 */
static void SaveCurrentSnapshot() {
    if (!PersonSnapshotSaveable(s_snapshot_owner)) {
        if (s_snapshot_owner == kPersonGuestId) {
            // 訪客內容不保留：切離/離開時直接清空。
            Assistant_ClearSession();
        }
        return;
    }
    PersonContentSnapshot snapshot;
    {
        std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
        snapshot.flow = std::move(Assistant_State().layout.flow);
        Assistant_State().layout.flow.clear();
        snapshot.page_index = Assistant_State().layout.page_index;
        snapshot.pin_flow_idx = Assistant_State().layout.pin_flow_idx;
        snapshot.has_a2ui_content = Assistant_State().layout.has_a2ui_content;
    }
    const size_t items = snapshot.flow.size();
    s_snapshots.Save(s_snapshot_owner, std::move(snapshot), items);
    // 清空其餘畫面狀態（pages/stream/控件）；flow 已移出，抑制快照丟棄通知。
    ++s_snapshot_clear_suppress;
    Assistant_ClearSession();
}

std::string AssistantPerson_HistoryOwner() {
    return s_snapshot_owner.empty() ? std::string(kPersonDefaultId) : s_snapshot_owner;
}

/** @brief 還原指定人員的快照到 layout 並同步重繪；無快照時 default 播種 SD 歷史，其餘空白 */
static void RestoreSnapshotFor(const std::string& person_id) {
    // 還原即切換落點：遞增內容世代，使切換前在途的舊人員 ingest 失效。
    Assistant_BumpContentEpoch();
    s_snapshot_owner = person_id;
    auto snapshot = s_snapshots.Take(person_id);
    if (snapshot.has_value()) {
        {
            std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
            Assistant_State().layout.flow = std::move(snapshot->flow);
            Assistant_State().layout.page_index = snapshot->page_index;
            Assistant_State().layout.pin_flow_idx = snapshot->pin_flow_idx;
            Assistant_State().layout.has_a2ui_content = snapshot->has_a2ui_content;
        }
        Assistant_RebuildPages();
        Assistant_TrimFlowToMaxPages();
        Assistant_ClampPageIndex();
        if (!Assistant_State().layout.pages.empty() && Assistant_State().layout.has_a2ui_content) {
            Assistant_HideIdleHint();
            Assistant_RenderCurrentPage();
        } else {
            Assistant_ShowIdleHint();
            Assistant_RenderCurrentPage();
        }
        return;
    }
    if (person_id == kPersonDefaultId) {
        // 無快照的 default 首次進入：播種本開機週期屬於 default 的 SD 會話歷史並同步渲染
        // （回放路徑的 PresentAppendUi 在畫面未 active 時不繪製，須在此補渲染）。
        // 人員 A/B 不播種 store：其內容保留由快照負責，播種會復活已丟棄內容。
        Assistant_ReplayHistoryFromStore(kPersonDefaultId);
        if (Assistant_State().layout.has_a2ui_content || !Assistant_State().layout.flow.empty()) {
            Assistant_HideIdleHint();
            Assistant_RenderCurrentPage();
        } else {
            Assistant_ShowIdleHint();
            Assistant_RenderCurrentPage();
        }
        return;
    }
    // 無快照的人員/訪客：明確清空內容並重繪空白，不只顯示閒置提示，
    // 確保前一位人員的畫面不殘留在電子紙上。
    Assistant_ShowIdleHint();
    Assistant_RenderCurrentPage();
}

void AssistantPerson_OnSessionCleared() {
    if (s_snapshot_clear_suppress > 0) {
        --s_snapshot_clear_suppress;
        return;
    }
    // 內容被明確清除（如 deleteSurface）：丟棄目前人員快照，避免重進時復活。
    s_snapshots.Discard(s_snapshot_owner);
}

static void StartDeferredSession() {
    if (!s_entry_pending) {
        return;
    }
    s_entry_pending = false;
    s_session_started = true;
    ConversationController::GetInstance().StartSession(s_entry_hold);
}

/** @brief 選人完成（已通過 PIN 驗證或無 PIN）：進對話延遲啟動，或工作中切換人員並重建工作階段 */
static void PickPersonVerified(const std::string& person_id) {
    const std::string before = PersonStore::GetInstance().CurrentPersonId();
    const std::string resolved = PersonStore::GetInstance().SelectCurrent(person_id);
    s_verified_id = resolved;
    ClosePicker();
    RefreshStrip();
    if (s_entry_pending) {
        RestoreSnapshotFor(resolved);
        StartDeferredSession();
        // 脈絡卡改版：入口選人若與閱讀脈絡歸屬不同人，橋接更新
        // person_id 並重送脈絡（同人 no-op）。
        BridgeOnPersonResolved(resolved);
        return;
    }
    if (s_session_started && resolved != before) {
        SaveCurrentSnapshot();
        RestoreSnapshotFor(resolved);
        ConversationController::GetInstance().SwitchPerson(person_id);
        // 脈絡卡改版：工作中切換人員，脈絡改歸屬新人並重送，
        // 卡片宣稱與實際注入對象一致。
        BridgeOnPersonResolved(resolved);
        const auto core = PersonStore::GetInstance().Snapshot();
        char message[96];
        std::snprintf(message, sizeof(message), LangString_PERSON_SWITCHED_FMT,
                      CurrentDisplayName(core, resolved).c_str());
        ScreenShowToast(message);
    }
}

/**
 * @brief 選人入口：目標人員有 PIN 且本次尚未驗證時先開 PIN 覆蓋層。
 * person_id 為空表示預設（逾時/取消）：預設有 PIN 時同樣需驗證，不可繞過。
 */
static void PickPerson(const std::string& person_id) {
    const auto core = PersonStore::GetInstance().Snapshot();
    const std::string target = person_id.empty() ? core.DefaultId() : person_id;
    if (!target.empty() && target != kPersonGuestId && target != s_verified_id && core.HasPin(target)) {
        OpenPinFor(target);
        return;
    }
    PickPersonVerified(person_id);
}

/** @brief PIN 驗證取消/失敗退路：進對話中取消改以訪客進入（訪客停用則離開對話畫面）；工作中取消回選人層 */
static void PinFallback() {
    if (s_entry_pending) {
        const auto core = PersonStore::GetInstance().Snapshot();
        if (core.GuestEnabled()) {
            PickPersonVerified(kPersonGuestId);
        } else {
            s_entry_pending = false;
            BridgeMarkReturnToBook();  // S4：閱讀語音問回書，恢復選取標記（無暫存 no-op）
            ScreenNavigateBack();
        }
        return;
    }
    OpenPicker();
}

static void ClosePin() {
    if (s_pin_mask != nullptr) {
        lv_obj_delete(s_pin_mask);
    }
    s_pin_person_id.clear();
    s_pin_attempts.Reset();
}

static void OpenPinFor(const std::string& person_id) {
    if (s_pin_mask != nullptr || s_strip == nullptr) {
        return;
    }
    const auto core = PersonStore::GetInstance().Snapshot();
    const auto* person = core.Find(person_id);
    if (person == nullptr) {
        PickPersonVerified(person_id);
        return;
    }
    s_pin_person_id = person_id;
    s_pin_attempts.Reset();
    auto* mask = lv_obj_create(lv_screen_active());
    s_pin_mask = mask;
    s_pin_modal.Bind(mask, [](void*) {
        ClosePin();
        PinFallback();
    });
    StripContainer(mask);
    lv_obj_set_size(mask, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_opa(mask, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(
        mask,
        [](lv_event_t*) {
            s_pin_mask = nullptr;
            s_pin_pad = nullptr;
        },
        LV_EVENT_DELETE, nullptr);

    auto* card = lv_obj_create(mask);
    StripContainer(card);
    lv_obj_set_width(card, LV_HOR_RES - UiSx(80));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, UiSx(20), 0);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, kScreenBorderW, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_radius(card, kScreenOptionRadius, 0);
    lv_obj_center(card);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);

    char title[128];
    std::snprintf(title, sizeof(title), LangString_PERSON_PIN_TITLE_FMT, person->name.c_str());
    PinPadConfig config;
    config.title = title;
    config.hint = LangString_PERSON_PIN_HINT;
    config.on_complete = [](const std::string& pin) {
        const auto core = PersonStore::GetInstance().Snapshot();
        if (core.VerifyPin(s_pin_person_id, pin)) {
            const std::string verified = s_pin_person_id;
            ClosePin();
            PickPersonVerified(verified);
            return;
        }
        if (s_pin_attempts.RegisterFailure()) {
            ClosePin();
            ScreenShowToast(LangString_PERSON_PIN_TOO_MANY);
            PinFallback();
            return;
        }
        if (s_pin_pad != nullptr) {
            PinPadSetError(s_pin_pad, LangString_PERSON_PIN_WRONG);
        }
    };
    config.on_cancel = []() {
        ClosePin();
        PinFallback();
    };
    s_pin_pad = PinPadCreate(card, std::move(config));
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

static void StopTopicsPoll() {
    if (s_topics_timer != nullptr) {
        lv_timer_delete(s_topics_timer);
        s_topics_timer = nullptr;
    }
    s_topics_request.reset();
}

static void ClosePicker() {
    if (s_picker_timer != nullptr) {
        lv_timer_delete(s_picker_timer);
        s_picker_timer = nullptr;
    }
    StopTopicsPoll();
    ++s_picker_generation;
    s_topic_labels.clear();
    if (s_picker_mask != nullptr) {
        lv_obj_delete(s_picker_mask);
    }
}

/** @brief 輪詢上次話題結果並填入選人層（失敗或逾時不顯示，不阻擋選人） */
static void OnTopicsPoll(lv_timer_t*) {
    if (s_topics_request == nullptr || s_picker_mask == nullptr) {
        StopTopicsPoll();
        return;
    }
    if (!s_topics_request->completed.load(std::memory_order_acquire)) {
        if (++s_topics_ticks > 100) {  // 約 20 秒放棄
            StopTopicsPoll();
        }
        return;
    }
    const auto request = s_topics_request;
    StopTopicsPoll();
    if (!request->ok) {
        return;
    }
    for (const auto& [person_id, label] : s_topic_labels) {
        const auto it = request->topics.find(person_id);
        if (it == request->topics.end() || label == nullptr || !lv_obj_is_valid(label)) {
            continue;
        }
        char text[160];
        std::snprintf(text, sizeof(text), LangString_PERSON_MEMORY_LAST_TOPIC_FMT, it->second.c_str());
        lv_label_set_text(label, text);
        lv_obj_clear_flag(label, LV_OBJ_FLAG_HIDDEN);
    }
    if (lv_obj_get_child_count(s_picker_mask) > 0) {
        lv_obj_center(lv_obj_get_child(s_picker_mask, 0));
    }
}

static void FetchPickerTopics() {
    if (!MemoryServiceConfigured() || s_topic_labels.empty()) {
        return;
    }
    s_topics_request = MemoryTopicsSubmit();
    if (s_topics_request == nullptr) {
        return;
    }
    s_topics_ticks = 0;
    s_topics_timer = lv_timer_create(OnTopicsPoll, 200, nullptr);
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
        lv_obj_set_width(btn, lv_pct(100));
        lv_obj_set_height(btn, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_hor(btn, kScreenOptionPad, 0);
        lv_obj_set_style_pad_ver(btn, UiSy(10), 0);
        lv_obj_set_style_pad_row(btn, UiSy(4), 0);
        lv_obj_set_style_radius(btn, kScreenOptionRadius, 0);
        lv_obj_set_style_border_width(btn, kScreenBorderW, 0);
        lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(btn, is_current ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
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
        auto* row = lv_obj_create(btn);
        StripContainer(row);
        lv_obj_set_size(row, lv_pct(100), UiSy(36));
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, UiSx(10), 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        auto* dot = PersonMarkerCreate(row, person.marker);
        if (is_current) {
            lv_obj_set_style_border_color(dot, UiColorBackground(), 0);
        }
        auto* name = lv_label_create(row);
        lv_label_set_text(name, person.name.c_str());
        lv_obj_set_style_text_font(name, UiFont(), 0);
        lv_obj_set_style_text_color(name, is_current ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_set_width(name, 0);
        lv_obj_set_flex_grow(name, 1);
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
        if (core.HasPin(person.id)) {
            auto* pin_badge = lv_label_create(row);
            lv_label_set_text(pin_badge, "PIN");
            lv_obj_set_style_text_font(pin_badge, UiFont(UiFontRole::Caption), 0);
            lv_obj_set_style_text_color(pin_badge, is_current ? UiColorBackground() : UiColorForeground(), 0);
            lv_obj_clear_flag(pin_badge, LV_OBJ_FLAG_CLICKABLE);
        }
        if (is_current) {
            auto* badge = lv_label_create(row);
            lv_label_set_text(badge, LangString_PERSON_PICKER_CURRENT);
            lv_obj_set_style_text_font(badge, UiFont(UiFontRole::Caption), 0);
            lv_obj_set_style_text_color(badge, UiColorBackground(), 0);
            lv_obj_clear_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        }
        auto* topic = lv_label_create(btn);
        lv_label_set_text(topic, "");
        lv_obj_set_width(topic, lv_pct(100));
        lv_label_set_long_mode(topic, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(topic, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(topic, is_current ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_clear_flag(topic, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(topic, LV_OBJ_FLAG_HIDDEN);
        s_topic_labels.emplace_back(person.id, topic);
    }

    {
        // 預設對話身分（無標記、無 PIN），與人員並列可選。
        const bool is_current = current == kPersonDefaultId;
        auto* btn = lv_obj_create(card);
        lv_obj_remove_style_all(btn);
        lv_obj_set_width(btn, lv_pct(100));
        lv_obj_set_height(btn, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_hor(btn, kScreenOptionPad, 0);
        lv_obj_set_style_pad_ver(btn, UiSy(10), 0);
        lv_obj_set_style_pad_row(btn, UiSy(4), 0);
        lv_obj_set_style_radius(btn, kScreenOptionRadius, 0);
        lv_obj_set_style_border_width(btn, kScreenBorderW, 0);
        lv_obj_set_style_border_color(btn, UiColorForeground(), 0);
        lv_obj_set_style_bg_color(btn, is_current ? UiColorForeground() : UiColorBackground(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
        HapticAttachClick(btn);
        lv_obj_add_event_cb(btn, [](lv_event_t*) { PickPerson(kPersonDefaultId); }, LV_EVENT_CLICKED, nullptr);
        auto* row = lv_obj_create(btn);
        StripContainer(row);
        lv_obj_set_size(row, lv_pct(100), UiSy(36));
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, UiSx(10), 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        auto* name = lv_label_create(row);
        lv_label_set_text(name, LangString_PERSON_DEFAULT_NAME);
        lv_obj_set_style_text_font(name, UiFont(), 0);
        lv_obj_set_style_text_color(name, is_current ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_set_width(name, 0);
        lv_obj_set_flex_grow(name, 1);
        lv_obj_clear_flag(name, LV_OBJ_FLAG_CLICKABLE);
        if (is_current) {
            auto* badge = lv_label_create(row);
            lv_label_set_text(badge, LangString_PERSON_PICKER_CURRENT);
            lv_obj_set_style_text_font(badge, UiFont(UiFontRole::Caption), 0);
            lv_obj_set_style_text_color(badge, UiColorBackground(), 0);
            lv_obj_clear_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        }
        auto* topic = lv_label_create(btn);
        lv_label_set_text(topic, "");
        lv_obj_set_width(topic, lv_pct(100));
        lv_label_set_long_mode(topic, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(topic, UiFont(UiFontRole::Caption), 0);
        lv_obj_set_style_text_color(topic, is_current ? UiColorBackground() : UiColorForeground(), 0);
        lv_obj_clear_flag(topic, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(topic, LV_OBJ_FLAG_HIDDEN);
        s_topic_labels.emplace_back(kPersonDefaultId, topic);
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
    FetchPickerTopics();
}

lv_coord_t AssistantPerson_StripHeight() {
    // 分人記憶僅小智自架服務商支援；其他服務商不顯示人員列。
    return ChatCloudIsXiaozhiSelfhost() ? kAssistantPersonStripH : 0;
}

void AssistantPerson_BuildStrip(lv_obj_t* scr, lv_coord_t header_h) {
    if (!ChatCloudIsXiaozhiSelfhost()) {
        return;
    }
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
    s_strip_switch = switch_label;
    lv_label_set_text_fmt(switch_label, "%s ›", LangString_PERSON_STRIP_SWITCH);
    lv_obj_set_style_text_font(switch_label, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(switch_label, UiColorForeground(), 0);
    lv_obj_clear_flag(switch_label, LV_OBJ_FLAG_CLICKABLE);
    auto* hint_label = lv_label_create(s_strip);
    s_strip_hint = hint_label;
    lv_label_set_text(hint_label, LangString_PERSON_STRIP_NO_PEOPLE);
    lv_obj_set_style_text_font(hint_label, UiFont(UiFontRole::Caption), 0);
    lv_obj_set_style_text_color(hint_label, UiColorForeground(), 0);
    lv_obj_clear_flag(hint_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(hint_label, LV_OBJ_FLAG_HIDDEN);
    RefreshStrip();
}

void AssistantPerson_OnScreenLoaded(bool hold_through) {
    s_session_started = false;
    s_verified_id.clear();
    s_snapshot_owner.clear();
    PersonStore::GetInstance().BeginEntry();
    if (!ChatCloudIsXiaozhiSelfhost()) {
        // 非小智自架服務商無分人記憶：不選人、不驗 PIN，直接啟動工作階段。
        s_entry_pending = false;
        s_session_started = true;
        ConversationController::GetInstance().StartSession(hold_through);
        return;
    }
    RefreshStrip();
    if (!Assistant_State().layout.flow.empty()) {
        // 非小智自架時期殘留的 layout 內容（服務商切換後首次進入）：先清空，
        // 避免與快照/回放內容混雜。此時 owner 為空，清除通知不丟棄任何快照。
        Assistant_ClearSession();
    }
    const auto core = PersonStore::GetInstance().Snapshot();
    if (core.NeedsEntryPicker()) {
        s_entry_pending = true;
        s_entry_hold = hold_through;
        OpenPicker();
        return;
    }
    if (core.EntryRequiresPin()) {
        // 固定預設人員有 PIN：驗證通過才啟動工作階段；取消改以訪客進入（訪客停用則離開）。
        s_entry_pending = true;
        s_entry_hold = hold_through;
        OpenPinFor(core.DefaultId());
        return;
    }
    s_entry_pending = false;
    s_session_started = true;
    RestoreSnapshotFor(PersonStore::GetInstance().CurrentPersonId());
    ConversationController::GetInstance().StartSession(hold_through);
    // 脈絡卡改版：無選人直接進入時也核對脈絡歸屬（預設人員可能與
    // 閱讀當下不同），不一致才重送。
    BridgeOnPersonResolved(PersonStore::GetInstance().CurrentPersonId());
}

void AssistantPerson_OnScreenUnloaded() {
    ClosePin();
    ClosePicker();
    if (ChatCloudIsXiaozhiSelfhost()) {
        // 離開對話畫面：保存目前人員內容快照（訪客則丟棄），重進時還原。
        SaveCurrentSnapshot();
        s_snapshot_owner.clear();
    }
    s_entry_pending = false;
    s_session_started = false;
    s_verified_id.clear();
    s_strip = nullptr;
    s_strip_dot = nullptr;
    s_strip_name = nullptr;
    s_strip_switch = nullptr;
    s_strip_hint = nullptr;
}
