#include "ui/apps/book/reader/book_voice_bridge.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#include <esp_log.h>
#include <lvgl.h>
#include "assets/lang_reader.h"
#include "business/conversation/conversation_controller.h"
#include "business/conversation/conversation_presentation.h"
#include "business/conversation/reading_ai.h"  // 脈絡重送（ReadingAiContextSubmit）
#include "sysmgmt/system_state.h"
#include "ui/apps/assistant/assistant_flow.h"
#include "ui/apps/assistant/assistant_screen.h"
#include "ui/apps/book/reader/book_note_editor.h"
#include "ui/apps/book/reader/book_reading_ai.h"  // 選取原文區塊共用 helper
#include "ui/apps/book/reader/book_selection_ui.h"  // S4：回書恢復選取標記
#include "ui/apps/book/reader/book_voice_bridge_snapshot.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_text.h"

// C 混合橋接第 1 項（voice-c-bridge-lifecycle-design.md）：
//  - D1：答案覆蓋頁掛在對話畫面 scr 之下（與閱讀頁 s_panel 不同棵樹）。
//  - D4：BridgeContext 持有選取拷貝；接手點在 ApplyAskResult(voice) 成功
//    分支、交接導覽之前（book_reading_ai.cc；面板保留到對話介面就緒）。
//  - D5：答案快照拷貝自 flow（點〔看全文〕時一次快照，不引用）。
//  - D2/D3：覆蓋頁專屬 1 秒看門計時器（隨面板生死，不常駐）。
// 看守二（本檔後補，設計 §3.2）：ConversationController::SetSessionEndedCallback
// ——會話結束（逾時／拜拜／斷線／主動離開）經 ScreenLvAsync 投遞到 LVGL
// 執行緒，BridgeOnSessionEnded() 轉 S6；看守二與 1 秒看門互為備援（看門
// 是底線，通知遺失時最多 1 秒後翻轉，§3.5 第 3 層）。
// 第 3 項（本檔後補）：C4 會話狀態行（UX 評估建議 3、設計 §3.3）。
// 看門每 1 秒更新狀態行＋〔回對話追問〕可用狀態；剩餘時間估算自
// ConversationController::LastActivityUs()（第 1 項留空的
// BridgeContext::last_activity_us 在此接上），拿不到時只顯示兩態。
// 估算歸零時不自行宣判死亡（權威檢查本 tick 已說活著，只退回不帶估算
// 的「對話進行中」）；「確認對話狀態中…」的中間態不另顯示——
// 看門每 tick 本來就重讀權威狀態，1 秒一閃的過渡文字在電子紙上只會徒增刷新。
//  - §9：BridgeReset() 冪等，掛在 ReleaseReaderSessionForLeave() 與
//    對話畫面 UNLOADED；DELETE guard 只清面板指標與計時器，不清字串。
//  - 第 7 項（Abel 2026-12-11 10:04 定案 (a)，UX 評估建議 7）：關頁走
//    §8 選項 (a)（關頁＝結束本輪），關頁時 Toast「已回書本，對話已結束」
//    （新字串 BOOK_AI_BACK_TO_BOOK_ENDED）；唯一觸發點是 BridgeCloseOverlay()
//    （〔關閉〕鈕＋第一次返回皆匯入此處），待機與文字問關頁不誤發。
// 第 4 項（本檔後補）：覆蓋頁〔存成備註〕存完留頁（R9／R10，見
// OnSaveAnswerAsNote）：寫盤成功不 ClosePanel，只 Toast「已存成備註」；
// 失敗留頁、提示沿用 ApplyNoteSave 現有機制；BridgeContext 與看門不動。
// 文字問答案頁維持「寫完關頁」（U6，待 Abel 定案）。
// 第 2 項（本檔後補）：C4 頂部「你的問題」行——問題文字與答案同一路徑、
// 同一次快照自 flow 取用（Assistant_SnapshotLatestQuestion，D5）；
// 拿不到時該行省略，不拿選取文字冒充。
// 第 5 項（本檔後補）：朗讀／停止鈕顯示閘門——查證：C4 覆蓋頁與文字問答案頁
// 皆無〔朗讀〕／〔停止播音〕鈕（線框圖〔停止 ■〕未實作，全倉亦無「朗讀」
// 字串），故不憑空生隱藏鈕，只留 s_ctx.read_aloud_playing 旗標＋
// BridgeSetReadAloudPlaying()／BridgeReadAloudPlaying()（預設 false＝不顯示），
// 顯示判斷見 BridgeShowReadAloudStopButton()（snapshot 標頭，主機可測）。
// 第 4 項（本檔後補）：覆蓋頁選取原文行——文字取 BridgeContext::scope_text
// （ApplyAskResult(voice) 成功分支、ClosePanel() 之前深拷貝的選取原文），
// 與 stt「你的問題」行來源不同、標籤不同；stt 拿不到時原文行仍顯示；
// 整頁問答 has_sel_range 為 false，不顯示。多行完整顯示、限高 5 行
// 區塊內捲動（Abel 2026-12-11 定案 A），與問題頁／答案頁共用 helper，
// 限高依各頁版面給定（問題頁 4 行／答案頁 12 行／覆蓋頁 9 行）。
// 後端完成時的接線點見 BridgeOverlayOpen() action_row 註解。

static constexpr const char* kBridgeLogTag = "VoiceBridge";

static BridgeContext s_ctx;
static lv_obj_t* s_overlay_panel = nullptr;          // 答案覆蓋頁（對話畫面子物件）
static lv_obj_t* s_overlay_scroll = nullptr;         // 覆蓋頁可捲動正文容器
static lv_obj_t* s_overlay_status_label = nullptr;   // 覆蓋頁會話狀態行（第 3 項）
static lv_obj_t* s_overlay_ask_again_btn = nullptr;  // 覆蓋頁〔回對話追問〕鈕
static lv_obj_t* s_overlay_prev_btn = nullptr;     // 覆蓋頁〔上一頁〕鈕（第 5 項）
static lv_obj_t* s_overlay_next_btn = nullptr;     // 覆蓋頁〔下一頁〕鈕（第 5 項）
static lv_obj_t* s_overlay_save_btn = nullptr;     // R6：覆蓋頁〔存成備註〕鈕（已存狀態）
static lv_obj_t* s_overlay_progress_label = nullptr;  // R16：覆蓋頁翻頁進度
static std::string s_saved_answer_text;            // R6：已存成備註的答案（同答案不重存）
static lv_timer_t* s_watchdog_timer = nullptr;       // 覆蓋頁專屬看門（隨面板生死）
static bool s_session_ended = false;                 // 看守二：本覆蓋頁實例是否已轉 S6（冪等旗標）
static lv_obj_t* s_fulltext_btn = nullptr;           // 對話畫面〔看全文〕鈕（隨畫面生死）
static lv_obj_t* s_context_card = nullptr;           // 脈絡卡（隨畫面生死）
static lv_obj_t* s_context_notice_label = nullptr;   // 脈絡卡下方提示行（隨畫面生死）
static BridgeContextClaim s_context_claim = BridgeContextClaim::kGone;  // S8：帶入宣稱狀態
// 脈絡卡改版：重送狀態。s_resend_request 在途時 poll timer 每 200ms
// 查完成（比照 book_reading_ai 的 OnAskPoll）；s_resend_person_id 是
// 在途重送的歸屬人員，完成時與目前 person_id 比對（切換人員競態）。
static ReadingAiRequest s_resend_request;
static lv_timer_t* s_resend_timer = nullptr;
static std::string s_resend_person_id;
static bool s_resend_failed = false;      // 上次重送失敗（卡片下錯誤行）
static bool s_person_mismatch = false;    // 人員已切換、脈絡尚未重送到新人
static bool s_first_turn_started = false; // 本會話首輪已開始（脈絡注入點已過）
static int64_t s_context_posted_us = 0;   // 脈絡最後成功送出時間（TTL 估算）
static int64_t s_last_assistant_append_us = 0;       // S10：最後 assistant 追加時間（串流判斷）
static bool s_overlay_new_content = false;           // S10：覆蓋頁快照後有新追加

// S8：會話結束回呼註冊（接手時註冊、BridgeReset 註銷；覆蓋頁開頁重複
// 註冊同一 lambda 無害）。lambda 不捕獲任何物件，只調靜態橋接函式。
static void RegisterSessionEndedCallback() {
    ConversationController::GetInstance().SetSessionEndedCallback(
        [](SessionEndedReason reason) { BridgeOnSessionEnded(reason); });
}

// S10：答案是否可能仍在串流（播音中或最近有追加；判斷本體為純函式）。
static bool AnswerStreamingLikely() {
    const bool speaking = SystemState::GetInstance().Device() == kDeviceStateSpeaking;
    return BridgeAnswerStreamingLikely(speaking, s_last_assistant_append_us, esp_timer_get_time());
}

// S10：覆蓋頁狀態行尾綴（生成中／有新內容）；無提示時回空字串。
static const char* OverlayNoticeSuffix(bool streaming_likely) {
    switch (BridgeOverlayContentNotice(streaming_likely, s_overlay_new_content)) {
        case BridgeOverlayNotice::kGenerating:
            return LangString_BOOK_AI_ANSWER_GENERATING_SUFFIX;
        case BridgeOverlayNotice::kNewContent:
            return LangString_BOOK_AI_NEW_CONTENT_SUFFIX;
        case BridgeOverlayNotice::kNone:
            return "";
    }
    return "";
}

static void StopWatchdog() {
    if (s_watchdog_timer != nullptr) {
        lv_timer_delete(s_watchdog_timer);
        s_watchdog_timer = nullptr;
    }
}

static void SetAskAgainEnabled(bool enabled) {
    if (s_overlay_ask_again_btn == nullptr || !lv_obj_is_valid(s_overlay_ask_again_btn)) {
        return;
    }
    if (enabled) {
        lv_obj_remove_state(s_overlay_ask_again_btn, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(s_overlay_ask_again_btn, LV_STATE_DISABLED);
    }
}

// 與文字答案頁共用翻頁鈕／進度更新：單頁隱藏整個翻頁列、動作列
// 釘底不跳位，多頁捲到邊界的一側變灰，兩處行為不分岔。
static void UpdateOverlayNavButtons() {
    BookReadingAiUpdateAnswerNavButtons(s_overlay_prev_btn, s_overlay_next_btn, s_overlay_progress_label,
                                        s_overlay_scroll);
}

// 第 3 項：更新會話狀態行＋〔回對話追問〕可用狀態，回傳本 tick 的權威狀態。
// 活著時先把控制器的最後活動時間接進 BridgeContext::last_activity_us
// （控制器回 0＝尚未記錄時保留舊值；舊值亦為 0 時狀態行不帶估算）。
// 只讀本地狀態、不發網路請求；不重連、不重建會話。
static BridgeSessionState UpdateSessionStatusLine() {
    const auto state = ConversationController::GetInstance().SessionStateForBridge();
    const bool alive = state != BridgeSessionState::kEnded;
    if (alive) {
        const int64_t last = ConversationController::GetInstance().LastActivityUs();
        if (last > 0) {
            s_ctx.last_activity_us = last;
        }
    }
    if (s_overlay_status_label != nullptr && lv_obj_is_valid(s_overlay_status_label)) {
        // R15：文字沒變不重設（倒數已 10 秒一桶），避免每秒局部刷新。
        // S10：尾綴標示快照未完成（生成中）或已過期（有新內容）；看門
        // 每 tick 重算，串流停下後尾綴自動切換／消失。
        const std::string text = BridgeSessionStatusText(
                                     alive, s_ctx.last_activity_us, esp_timer_get_time(),
                                     LangString_BOOK_AI_SESSION_ALIVE,
                                     LangString_BOOK_AI_SESSION_ENDED_SHORT,
                                     LangString_BOOK_AI_SESSION_ALIVE_MIN_FMT,
                                     LangString_BOOK_AI_SESSION_ALIVE_SEC_FMT) +
                                 OverlayNoticeSuffix(alive && AnswerStreamingLikely());
        if (text != lv_label_get_text(s_overlay_status_label)) {
            lv_label_set_text(s_overlay_status_label, text.c_str());
        }
    }
    SetAskAgainEnabled(alive);
    return state;
}

// 覆蓋頁看門：每 1 秒讀一次會話權威狀態（顯示用，可過期 1 秒）；
// 死了 → 狀態行改「對話已結束」、〔回對話追問〕變灰、停計時器（S5→S6，§3.2／§4.2）。
static void OnWatchdogTick(lv_timer_t* timer) {
    // 第一行檢查面板有效，無效即自刪並返回（§3.5 第 3 層）。
    if (s_overlay_panel == nullptr || !lv_obj_is_valid(s_overlay_panel)) {
        if (timer != nullptr) {
            lv_timer_delete(timer);
        }
        if (s_watchdog_timer == timer) {
            s_watchdog_timer = nullptr;
        }
        return;
    }
    if (UpdateSessionStatusLine() == BridgeSessionState::kEnded) {
        // 看守二冪等旗標：看門先轉 S6，後到的結束回呼即丟棄（不重複轉態）。
        // S8：回呼遺失時看門是底線，帶入宣稱同步轉結束提示。
        s_session_ended = true;
        s_context_claim = BridgeContextClaimOnSessionEnded(s_context_claim);
        StopWatchdog();
    }
}

static void StartWatchdog() {
    StopWatchdog();
    s_watchdog_timer = lv_timer_create(OnWatchdogTick, 1000, nullptr);
    if (s_watchdog_timer == nullptr) {
        ESP_LOGW(kBridgeLogTag, "watchdog timer create failed");
    }
}

// 看守二（設計 §3.2）：會話結束回呼的 LVGL 執行緒端。
//
// 本函式只在 LVGL 執行緒執行（控制器經 ScreenLvAsync 投遞，見
// ConversationController::NotifySessionEnded），可直接碰 LVGL 物件與橋接字串。
// 轉 S6 的條件（純函式 BridgeSessionEndedShouldTransition，主機可測）：
// 覆蓋頁開著且本實例尚未轉 S6。S8 起另有帶入宣稱轉換：閱讀會話且宣稱
// 仍成立 → 轉結束提示（卡片下提示行改結束文案），
// 覆蓋頁沒開也要處理——回呼因此在接手時即註冊（見
// BridgeCaptureFromReadingAi），不再只限覆蓋頁期間。兩者皆已處理
// （同一會話結束重複投遞：網路錯誤＋通道關閉、goodbye＋通道關閉、
// 裝置端收尾＋通道關閉，皆為同一事件的多路到達）時什麼都不做——
// 不重複轉態、不重複 Toast（本函式本來就不發 Toast）。
// 注意：狀態行不經 UpdateSessionStatusLine() 重讀——通知到達時權威狀態
// 可能尚未翻轉（例如網路錯誤先於通道關閉到達），重讀會把「對話已結束」
// 蓋回「對話進行中」；直接寫既有結束字串（S10 尾綴照加：快照後有新
// 內容時結束後仍須標示）。原因僅記 log（映射表見 conversation_controller.h）。
void BridgeOnSessionEnded(SessionEndedReason reason) {
    const bool overlay_transition = BridgeSessionEndedShouldTransition(BridgeOverlayIsOpen(), s_session_ended);
    // 脈絡卡改版：kClaimed／kGone／kEndedIdle 結束都轉 kEnded（結束行
    // 再出現、下次按住再重送）；已是 kEnded 的重複投遞不轉（冪等）。
    const bool claim_transition =
        s_ctx.reading_voice_session && s_context_claim != BridgeContextClaim::kEnded;
    if (!overlay_transition && !claim_transition) {
        return;
    }
    const char* reason_name = "unknown";
    switch (reason) {
        case SessionEndedReason::kTimeout:
            reason_name = "timeout";
            break;
        case SessionEndedReason::kGoodbye:
            reason_name = "goodbye";
            break;
        case SessionEndedReason::kDisconnected:
            reason_name = "disconnected";
            break;
        case SessionEndedReason::kStoppedByDevice:
            reason_name = "stopped-by-device";
            break;
    }
    ESP_LOGI(kBridgeLogTag, "session ended: %s (overlay=%d claim=%d)", reason_name,
             overlay_transition ? 1 : 0, claim_transition ? 1 : 0);
    if (claim_transition) {
        s_context_claim = BridgeContextClaimOnSessionEnded(s_context_claim);
        s_first_turn_started = false;  // 下一個會話首輪尚未開始，脈絡可重送注入
    }
    if (overlay_transition) {
        s_session_ended = true;
        if (s_overlay_status_label != nullptr && lv_obj_is_valid(s_overlay_status_label)) {
            const std::string text =
                std::string(LangString_BOOK_AI_SESSION_ENDED_SHORT) + OverlayNoticeSuffix(false);
            lv_label_set_text(s_overlay_status_label, text.c_str());
        }
        SetAskAgainEnabled(false);
        StopWatchdog();
    }
    // S8＋脈絡卡：卡片下提示行改結束文案（覆蓋頁開著時卡片本就隱藏，
    // 刷新為 no-op 顯示面，但裝置狀態轉移照跑）。
    BridgeRefreshHintBand();
}

// 覆蓋頁掛 LV_EVENT_DELETE 自清（89.35 同款）：只清面板指標與計時器，
// 不清 BridgeContext 字串（§9：DELETE 只保證「面板死了」，不保證「本輪結束了」）。
static void AttachOverlayDeleteGuard() {
    lv_obj_add_event_cb(
        s_overlay_panel,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_overlay_panel) {
                s_overlay_panel = nullptr;
                s_overlay_scroll = nullptr;
                s_overlay_status_label = nullptr;
                s_overlay_ask_again_btn = nullptr;
                s_overlay_prev_btn = nullptr;
                s_overlay_next_btn = nullptr;
                s_overlay_save_btn = nullptr;
                s_overlay_progress_label = nullptr;
                StopWatchdog();
            }
        },
        LV_EVENT_DELETE, nullptr);
}

// 只關覆蓋頁面板（不導覽、不清橋接）：〔回對話追問〕跳回同一會話用（§4.2）。
static void CloseOverlayPanelOnly() {
    StopWatchdog();
    // S8：回呼不再隨覆蓋頁關閉註銷——〔回對話追問〕跳回後會話結束仍須
    // 通知提示行改文案。註銷點只剩 BridgeReset()（離書／關覆蓋頁回書／
    // 待機覆蓋頁／UNLOADED）。投遞在途的回呼到達時覆蓋頁已關，
    // BridgeOnSessionEnded() 只轉帶入宣稱、不碰已刪面板。
    s_session_ended = false;
    s_overlay_new_content = false;  // S10：快照丟棄，重新開啟重新快照
    if (s_overlay_panel != nullptr && lv_obj_is_valid(s_overlay_panel)) {
        lv_obj_delete(s_overlay_panel);
        // DELETE guard 已歸空面板／捲動／按鈕指標。
    }
    s_overlay_panel = nullptr;
    s_overlay_scroll = nullptr;
    s_overlay_status_label = nullptr;
    s_overlay_ask_again_btn = nullptr;
    s_overlay_prev_btn = nullptr;
    s_overlay_next_btn = nullptr;
    s_overlay_save_btn = nullptr;
    s_overlay_progress_label = nullptr;
    // 覆蓋頁關了（〔回對話追問〕跳回同一會話），脈絡卡依目前狀態重新出現。
    BridgeRefreshHintBand();
}

void BridgeCaptureFromReadingAi(const BookSourceRange& range, bool has_range, const std::string& scope_text,
                                const std::string& book_title, const std::string& person_id) {
    // S11：新一輪接手先清已存狀態，上一輪同文案答案不可鎖死本輪存備註。
    s_saved_answer_text.clear();
    // 接手是深拷貝；接手失敗（記憶體不足）時寧可無範圍，也不可讓
    // ClosePanel() 之後才去讀已清空的 s_sel_range（§5.2）。
    try {
        BridgeContext next;
        next.sel_range = range;
        next.has_sel_range = has_range && SourceBefore(range.start, range.end);
        next.scope_text = scope_text;
        // 脈絡卡改版：重送用的有界副本。scope_text 未超送出上限
        // 8000 bytes 時不另存（重送直接用 scope_text，RAM 增量 0）；
        // 超限才存截斷副本（與實際送出的那份相同）。
        if (scope_text.size() > kBridgeMaxContextBytes) {
            next.context_text = BridgeTruncateUtf8(scope_text, kBridgeMaxContextBytes);
        }
        next.book_title = book_title;
        next.person_id = person_id;
        // 立旗——本輪是閱讀語音問會話，脈絡卡在對話畫面常駐出現；
        // 一般語音對話不經此接手，旗標維持 false。
        next.reading_voice_session = true;
        s_ctx = std::move(next);
        // S8：新一輪帶入宣稱成立；S10 串流／新內容狀態歸零。
        s_context_claim = BridgeContextClaim::kClaimed;
        s_last_assistant_append_us = 0;
        s_overlay_new_content = false;
        // 脈絡卡改版：新一輪覆蓋舊卡片與重送狀態；脈絡剛成功送出
        // （ApplyAskResult 成功分支才接手），TTL 自此刻起算。在途的
        // 舊重送直接丟棄（結果無人接收，伺服器端至多留一份舊脈絡
        // 待 TTL 過期，新脈絡隨後送出覆蓋同鍵）。
        if (s_resend_timer != nullptr) {
            lv_timer_delete(s_resend_timer);
            s_resend_timer = nullptr;
        }
        s_resend_request.reset();
        s_resend_person_id.clear();
        s_resend_failed = false;
        s_person_mismatch = false;
        s_first_turn_started = false;
        s_context_posted_us = esp_timer_get_time();
        // S8：接手即註冊會話結束回呼（覆蓋頁沒開時結束也要改提示行）；
        // BridgeReset() 註銷。此刻無進行中會話（人在閱讀頁），無舊會話
        // 結束投遞誤傷新宣稱的窗口。
        RegisterSessionEndedCallback();
    } catch (...) {
        ESP_LOGE(kBridgeLogTag, "capture failed: out of memory, selection dropped");
        s_ctx = BridgeContext{};
        s_context_claim = BridgeContextClaim::kGone;
    }
}

void BridgeSetReadAloudPlaying(bool playing) {
    s_ctx.read_aloud_playing = playing;
}

bool BridgeReadAloudPlaying() {
    return s_ctx.read_aloud_playing;
}

bool BridgeIsReadingVoiceSession() {
    return s_ctx.reading_voice_session;
}

bool BridgeIdleGreetingVisible() {
    return BridgeShowIdleGreeting(s_ctx.reading_voice_session);
}

bool BridgeIdleFeaturesVisible() {
    return BridgeShowIdleFeatures(s_ctx.reading_voice_session);
}

void BridgeReset() {
    StopWatchdog();
    // S6：橋接重置（離書／待機／關覆蓋頁）時取消附加／取代確認框，
    // 不留孤兒框在對話畫面上；框未開時 no-op。
    BookNoteEditorCancelAiConfirmDialog();
    // 看守二：註銷回呼＋冪等旗標歸零。此處是最後防線：UNLOADED／離書路徑
    // 面板經 DELETE guard 死亡，不經 CloseOverlayPanelOnly；無論哪條路徑
    // 到這裡，回呼都不許殘留（否則下次開頁前投遞的結束通知會指到已清的橋接狀態）。
    ConversationController::GetInstance().SetSessionEndedCallback(nullptr);
    s_session_ended = false;
    s_saved_answer_text.clear();  // S11：已存狀態不跨會話殘留
    s_ctx = BridgeContext{};
    s_context_claim = BridgeContextClaim::kGone;  // S8：宣稱不跨會話殘留
    s_last_assistant_append_us = 0;
    s_overlay_new_content = false;
    // 脈絡卡改版：重送狀態一併歸零；在途重送丟棄（結果無人接收）。
    if (s_resend_timer != nullptr) {
        lv_timer_delete(s_resend_timer);
        s_resend_timer = nullptr;
    }
    s_resend_request.reset();
    s_resend_person_id.clear();
    s_resend_failed = false;
    s_person_mismatch = false;
    s_first_turn_started = false;
    s_context_posted_us = 0;
    // S8：物件隨對話畫面生死、不刪物件；但待機覆蓋頁路徑畫面不死，
    // 只歸空指標會讓脈絡卡／〔看全文〕鈕在喚醒後殘留顯示
    // （且指標已空、刷新救不回來）。歸空前先隱藏，物件有效才碰。
    for (lv_obj_t* obj : {s_fulltext_btn, s_context_card, s_context_notice_label}) {
        if (obj != nullptr && lv_obj_is_valid(obj)) {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
        }
    }
    s_fulltext_btn = nullptr;
    s_context_card = nullptr;
    s_context_notice_label = nullptr;
}

bool BridgeOverlayIsOpen() {
    return s_overlay_panel != nullptr && lv_obj_is_valid(s_overlay_panel);
}

// 橋接不直接碰 assistant_screen_priv.h（私有標頭，僅同目錄可用）：
// flow 快照與有無答案 turn 經 Assistant_SnapshotLatestAnswer()／
// Assistant_FlowHasAssistantTurn()（assistant_flow.h），對話畫面 scr
// 經 AssistantScreen::ScreenObject()（assistant_screen.h）。
bool BridgeSnapshotAnswer() {
    // 快照在 LVGL 執行緒讀 flow（assistant 側持 session_mu）；結果拷貝
    // 進橋接自有 std::string，不引用 flow（D5）。
    return Assistant_SnapshotLatestAnswer(s_ctx.answer);
}

// 第 2 項：與答案快照同一路徑、同一把鎖，快照產生最新答案的那則使用者
// turn（stt 辨識文字）。拿不到時 question 留空（BridgeOverlayOpen 省略
// 該行，不拿選取文字冒充）。
bool BridgeSnapshotQuestion() {
    return Assistant_SnapshotLatestQuestion(s_ctx.question);
}

static lv_obj_t* BridgeButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* user_data = nullptr) {
    auto* button = lv_button_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_height(button, UiSy(52));
    lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, UiSx(8), 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_text_color(button, UiColorForeground(), 0);
    lv_obj_set_style_text_font(button, UiFont(), 0);
    // 第 3 項：變灰看得出無效——〔回對話追問〕死了時整顆鈕（含文字與邊框）以半透明
    // 呈現（app_store 同款 LV_OPA_50＋LV_STATE_DISABLED 寫法）；LVGL 的
    // DISABLED 狀態本身就不派發點按，變灰＋點了無效兩層都在這裡。
    lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);
    auto* label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    // 尺寸確定後依實際字型適配標籤，與文字答案頁 AiButton 一致，
    // 底部列標籤不被按鈕邊框硬裁切。
    lv_obj_add_event_cb(button, ScreenFitButtonLabelOnSize, LV_EVENT_SIZE_CHANGED, label);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, user_data);
    return button;
}

// 〔回對話追問〕（S5→S7）：權威檢查活著 → 關覆蓋頁回同一會話，歷史不動；
// 死了 → 不關頁（留 S6 繼續讀答案）、按鈕變灰、Toast、停看門（§4.2）。
static void OnAskAgain() {
    const auto state = ConversationController::GetInstance().SessionStateForBridge();
    if (state == BridgeSessionState::kEnded) {
        SetAskAgainEnabled(false);
        StopWatchdog();
        ScreenShowToast(LangString_BOOK_AI_SESSION_ENDED);
        return;
    }
    CloseOverlayPanelOnly();
}

// 〔存成備註〕（第 4 項，R9／R10）：存完留在覆蓋頁，不關頁。
// 寫盤走現成 BookNoteEditorSaveAiAnswer() 背景任務；完成回呼只 Toast，
// 不碰橋接狀態——成功 → Toast「已存成備註」；失敗 → 什麼都不做，
// 失敗提示沿用 ApplyNoteSave 的現有機制（錯誤字串／BOOK_SEL_SAVE_FAILED），
// 不另發明。BridgeContext（選取／答案／看門計時器）一律不動：答案文字
// 還在、〔回對話追問〕變灰／可用照看門邏輯繼續走、1 秒看門繼續跑、選取不清除，
// 存完可繼續追問、可重複存（同範圍 Update），不用重選。
// 註：ApplyNoteSave 成功時會先 Toast 一次 BOOK_SEL_NOTE_SAVED（「備註已
// 儲存」），隨後才呼叫本回呼；ScreenShowToast 會立刻刪掉舊 Toast 再建新
// 的，兩次呼叫在同一個 LVGL 任務處理內、尚未刷新電子紙，使用者實際只
// 看到「已存成備註」。回呼不碰任何面板／計時器／BridgeContext——寫盤完成
// 時使用者可能已關頁（Toast 掛在 lv_layer_top，全域有效）。
// 文字問答案頁的〔存成備註〕一律不改（維持「寫完關頁」，見
// book_reading_ai.cc OnSaveAnswerAsNote；是否一起改是 U6，待 Abel 定案）。
static void OnSaveAnswerAsNote() {
    if (!s_ctx.has_sel_range || s_ctx.answer.empty()) {
        return;
    }
    const BookSourceRange range = s_ctx.sel_range;
    const std::string excerpt = s_ctx.scope_text;
    const std::string answer = s_ctx.answer;
    BookNoteEditorSaveAiAnswer(range, excerpt, answer,
                               [answer](bool ok, bool note_truncated, bool excerpt_truncated) {
        if (!ok) {
            return;
        }
        if (note_truncated) {
            // S7(a)：只存入前段——Toast 明示且不禁用按鈕、不記已存（同文字頁）。
            ScreenShowToast(LangString_BOOK_SEL_NOTE_TRUNCATED_SAVED);
            return;
        }
        // R6：已存狀態改字＋變灰（與文字答案頁一致）。
        s_saved_answer_text = answer;
        if (s_overlay_save_btn != nullptr && lv_obj_is_valid(s_overlay_save_btn)) {
            auto* label = lv_obj_get_child(s_overlay_save_btn, 0);
            if (label != nullptr) {
                lv_label_set_text(label, LangString_BOOK_AI_NOTE_SAVED);
            }
            BookReadingAiSetSavedNoteButtonState(s_overlay_save_btn);
        }
        // S7(c)：摘錄截斷也要明示，不被「已存成備註」蓋掉。
        ScreenShowToast(excerpt_truncated ? LangString_BOOK_SEL_EXCERPT_TRUNCATED_SAVED
                                          : LangString_BOOK_AI_NOTE_SAVED);
    });
}

// 動作列 flex 權重依標籤實際寬度分配：三鈕等寬時 397 英文
// 「Saved as note」162px 塞不進約 144px 按鈕；依文案加權後
// 存成備註／回對話追問分得較寬、關閉較窄，各語言皆完整顯示。
static int BridgeActionGrow(const char* text, const char* alt_text = nullptr) {
    lv_coord_t width = ScreenMeasureTextWidth(UiFont(), text);
    if (alt_text != nullptr) {
        width = std::max(width, ScreenMeasureTextWidth(UiFont(), alt_text));
    }
    return std::max(1, static_cast<int>(width + UiSx(24)));
}

void BridgeOverlayOpen() {
    if (BridgeOverlayIsOpen()) {
        ESP_LOGW(kBridgeLogTag, "overlay open: already open, ignored");
        return;
    }
    auto* scr = AssistantScreen::ScreenObject();
    if (scr == nullptr) {
        ESP_LOGW(kBridgeLogTag, "overlay open: no assistant screen");
        return;
    }
    // 快照（§6.1：點〔看全文〕的當下一次快照）；失敗時答案留空，覆蓋頁
    // 顯示「尚未收到答案文字」，不顯示上一輪殘留（§6.5）。
    s_ctx.answer.clear();
    s_overlay_new_content = false;  // S10：新快照起點，之後的追加才算新內容
    BridgeSnapshotAnswer();
    // 第 2 項：同一次快照問題文字；拿不到時 question 留空，C4 省略該行。
    s_ctx.question.clear();
    BridgeSnapshotQuestion();

    auto* panel = lv_obj_create(scr);
    s_overlay_panel = panel;
    AttachOverlayDeleteGuard();
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(panel, 0, 0);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, UiSx(16), 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(panel, UiSy(10), 0);
    auto* title = lv_label_create(panel);
    lv_label_set_text(title, LangString_BOOK_AI_ASK);
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    // 第 3 項：C4 會話狀態行（標題下方）。活著：「對話進行中（約 X 分鐘／秒
    // 後結束）」或不帶估算的「對話進行中」；死了：「對話已結束」。文字由
    // UpdateSessionStatusLine() 每 1 秒（看門）更新；面板關閉即停更。
    auto* status_label = lv_label_create(panel);
    s_overlay_status_label = status_label;
    lv_label_set_text(status_label, LangString_BOOK_AI_SESSION_ALIVE);
    lv_label_set_long_mode(status_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(status_label, lv_pct(100));
    lv_obj_set_style_text_font(status_label, UiFont(), 0);
    lv_obj_set_style_text_color(status_label, UiColorForeground(), 0);
    // 整頁問範圍標示（Abel 2026-12-12 定案）：文字問問題頁／答案頁 R17 已有
    // 「問這頁」標示，語音覆蓋頁漏了，整頁問時覆蓋頁只剩問答、看不出問的
    // 範圍。重用同一字串與呈現（Emphasis 字重）；選取問有原文區塊，不加。
    // 守門帶 reading_voice_session：非閱讀會話（理論上〔看全文〕已限閱讀
    // 會話才出現）不誤標「問這頁」。
    if (s_ctx.reading_voice_session && !s_ctx.has_sel_range) {
        auto* scope_label = lv_label_create(panel);
        lv_label_set_text(scope_label, LangString_BOOK_AI_ASK_PAGE);
        lv_obj_set_style_text_font(scope_label, UiFont(UiFontRole::Emphasis), 0);
        lv_obj_set_style_text_color(scope_label, UiColorForeground(), 0);
    }
    // 第 2 項：C4 頂部「你的問題」行（標題下方、分隔線之上）。問題文字
    // 來自 flow 的 stt（§6.1）；拿不到時整行省略，不影響答案與按鈕。
    if (!s_ctx.question.empty()) {
        const lv_font_t* font = UiFont();
        const lv_coord_t content_w = LV_HOR_RES - UiSx(32);  // 面板左右各 16px 內距
        std::string shown = s_ctx.question;
        const std::string line =
            std::string(LangString_BOOK_AI_YOUR_QUESTION) + "「" + shown + "」";
        if (ScreenMeasureTextWidth(font, line.c_str()) > content_w) {
            // 只截問題本身，保留前綴與收尾引號；截斷用現成像素寬度慣例
            // ScreenEllipsizeText（末尾加單字「…」，UTF-8 安全）。
            const std::string fixed = std::string(LangString_BOOK_AI_YOUR_QUESTION) + "「」";
            const lv_coord_t budget = content_w - ScreenMeasureTextWidth(font, fixed.c_str());
            shown = ScreenEllipsizeText(s_ctx.question, font, budget);
        }
        const std::string display =
            std::string(LangString_BOOK_AI_YOUR_QUESTION) + "「" + shown + "」";
        auto* question_label = lv_label_create(panel);
        lv_label_set_text(question_label, display.c_str());
        lv_label_set_long_mode(question_label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(question_label, lv_pct(100));
        lv_obj_set_style_text_font(question_label, font, 0);
        lv_obj_set_style_text_color(question_label, UiColorForeground(), 0);
        auto* divider = lv_obj_create(panel);
        lv_obj_remove_style_all(divider);
        lv_obj_set_width(divider, lv_pct(100));
        lv_obj_set_height(divider, 1);
        lv_obj_set_style_bg_color(divider, UiColorForeground(), 0);
        lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    }
    // 第 4 項：選取原文區塊（「你的問題」行下方、答案捲動區上方）。文字取
    // BridgeCaptureFromReadingAi 深拷貝進 s_ctx.scope_text 的選取原文，與
    // stt「你的問題」來源不同、標籤不同，不可互相代用；stt 拿不到（「你的
    // 問題」行省略）時原文區塊仍顯示。整頁問答 has_sel_range 為 false，
    // 不顯示。呈現比照備註摘錄、與問題頁／答案頁共用同一 helper
    // （Abel 2026-12-11 定案 A，取代單行「…」截斷）；限高 9 行（約
    // 396px），答案捲動區仍保留約 400px 可用。
    if (s_ctx.has_sel_range && !s_ctx.scope_text.empty()) {
        BookReadingAiAddSelectedTextBlock(panel, s_ctx.scope_text, 9);
    }
    auto* scroll = lv_obj_create(panel);
    s_overlay_scroll = scroll;
    lv_obj_remove_style_all(scroll);
    lv_obj_set_width(scroll, lv_pct(100));
    lv_obj_set_flex_grow(scroll, 1);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
    auto* label = lv_label_create(scroll);
    lv_label_set_text(label, s_ctx.answer.empty() ? LangString_BOOK_AI_NO_ANSWER_TEXT : s_ctx.answer.c_str());
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, lv_pct(100));
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_line_space(label, UiSy(6), 0);
    // 第 5 項：捲動即更新翻頁鈕狀態（手勢／硬體鍵捲動也走這裡）。
    lv_obj_add_event_cb(scroll, [](lv_event_t*) { UpdateOverlayNavButtons(); }, LV_EVENT_SCROLL, nullptr);

    auto* nav_row = lv_obj_create(panel);
    lv_obj_remove_style_all(nav_row);
    lv_obj_set_width(nav_row, lv_pct(100));
    lv_obj_set_height(nav_row, UiSy(52));
    lv_obj_set_flex_flow(nav_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(nav_row, UiSx(8), 0);
    auto* prev = BridgeButton(nav_row, LangString_BOOK_AI_PREV, [](lv_event_t*) { BridgeOverlayScrollBy(-1); });
    auto* next = BridgeButton(nav_row, LangString_BOOK_AI_NEXT, [](lv_event_t*) { BridgeOverlayScrollBy(1); });
    s_overlay_prev_btn = prev;
    s_overlay_next_btn = next;
    s_overlay_progress_label = BookReadingAiAddProgressLabel(nav_row);  // R16＋S13：固定寬進度標籤
    lv_obj_set_flex_grow(prev, 1);
    lv_obj_set_flex_grow(next, 1);

    auto* action_row = lv_obj_create(panel);
    lv_obj_remove_style_all(action_row);
    lv_obj_set_width(action_row, lv_pct(100));
    lv_obj_set_height(action_row, UiSy(52));
    lv_obj_set_flex_flow(action_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(action_row, UiSx(8), 0);
    // 第 5 項：此列不建〔朗讀〕／〔停止播音〕鈕——朗讀後端未完成，後端完成前
    // 不得出現按了沒反應的播音鈕。後端完成時的接線點：只在
    // BridgeShowReadAloudStopButton(BridgeReadAloudPlaying()) 為真時在此列
    // 建〔停止播音〕鈕（播音進行中才顯示），播完／停播後端翻回 false 即隱藏
    // 該鈕；文字問答案頁（book_reading_ai.cc ApplyAskResult）同閘門。
    // 選區問答才有〔存成備註〕（整頁／整段問答沒有固定選取範圍可寫回，
    // 與文字答案頁同一守門條件）；答案為空時也不出現。
    if (s_ctx.has_sel_range && !s_ctx.answer.empty()) {
        const bool already_saved = !s_saved_answer_text.empty() && s_saved_answer_text == s_ctx.answer;
        auto* save_note = BridgeButton(
            action_row, already_saved ? LangString_BOOK_AI_NOTE_SAVED : LangString_BOOK_AI_SAVE_NOTE,
            [](lv_event_t*) { OnSaveAnswerAsNote(); });
        if (already_saved) {
            BookReadingAiSetSavedNoteButtonState(save_note);
        }
        s_overlay_save_btn = save_note;
        // 權重以較寬的已存標籤為準，存完改字也不裁切。
        lv_obj_set_flex_grow(save_note,
                             BridgeActionGrow(LangString_BOOK_AI_SAVE_NOTE, LangString_BOOK_AI_NOTE_SAVED));
    }
    auto* ask_again =
        BridgeButton(action_row, LangString_BOOK_AI_ASK_AGAIN, [](lv_event_t*) { OnAskAgain(); });
    s_overlay_ask_again_btn = ask_again;
    auto* close = BridgeButton(action_row, LangString_BOOK_AI_CLOSE, [](lv_event_t*) { BridgeCloseOverlay(); });
    lv_obj_set_flex_grow(ask_again, BridgeActionGrow(LangString_BOOK_AI_ASK_AGAIN));
    lv_obj_set_flex_grow(close, BridgeActionGrow(LangString_BOOK_AI_CLOSE));

    // 第 3 項：開頁先上漆一次狀態行＋〔回對話追問〕可用狀態（S6 開頁即變灰），
    // 再決定是否啟動看門——會話已結束（S6）即不啟動（已無需再查）。
    const bool overlay_alive = UpdateSessionStatusLine() != BridgeSessionState::kEnded;
    // 看守二（設計 §3.2）＋S8：回呼接手時已註冊，開頁重複註冊同一
    // lambda 無害（S6 開頁亦註冊：投遞到達時冪等旗標已立，直接丟棄）；
    // 註銷只在 BridgeReset()。
    s_session_ended = !overlay_alive;
    RegisterSessionEndedCallback();
    if (overlay_alive) {
        StartWatchdog();
    }
    // 第 5 項：建頁即上漆一次翻頁鈕狀態——單頁答案開頁即隱藏兩顆翻頁鈕。
    // 先強制排版，否則 flex 尚未算出捲動區尺寸、scroll_bottom 讀到 0，
    // 多頁答案也會被誤判為單頁。
    lv_obj_update_layout(panel);
    UpdateOverlayNavButtons();
}

void BridgeMarkReturnToBook() {
    BookSelectionMarkAwaitingResume();
}

void BridgeCloseOverlay() {
    if (!BridgeOverlayIsOpen()) {
        return;
    }
    CloseOverlayPanelOnly();
    BridgeReset();
    BridgeMarkReturnToBook();  // S4：回書重開完成後恢復選取（同書同頁才恢復）
    // 第 7 項（Abel 2026-12-11 10:04 定案 (a)，UX 評估建議 7）：關頁＝結束
    // 本輪，Toast 事後告知「已回書本，對話已結束」。Toast 掛在 lv_layer_top，
    // 全域有效，導覽後仍顯示 3 秒；放在 ScreenNavigateBack() 之前發，導覽
    // 不論同步／非同步都看得到。待機（BridgeCloseOverlayForStandby）與文字
    // 問答案頁關頁不走這裡，不會誤發。
    ScreenShowToast(LangString_BOOK_AI_BACK_TO_BOOK_ENDED);
    ScreenNavigateBack();  // UNLOADED → StopSession()，結束會話回閱讀頁
}

void BridgeCloseOverlayForStandby() {
    if (BridgeOverlayIsOpen()) {
        CloseOverlayPanelOnly();
        BridgeReset();
        return;
    }
    // S8＋脈絡卡：覆蓋頁未開時待機不清橋接（卡片與完整文字保留），
    // 但喚醒是新會話、原脈絡已被消耗或過期：帶入宣稱轉結束提示，
    // 喚醒刷新時卡片下提示行顯示結束文案，按住說話先重送脈絡再開
    // 新會話首輪。待機收尾 StopSession 的結束回呼隨後到達亦是同一
    // 轉換，冪等。
    if (s_ctx.reading_voice_session) {
        s_context_claim = BridgeContextClaimOnSessionEnded(s_context_claim);
        s_first_turn_started = false;
    }
}

bool BridgeOverlayScrollBy(int dir) {
    if (s_overlay_scroll == nullptr || !lv_obj_is_valid(s_overlay_scroll)) {
        return false;
    }
    if (dir < 0) {
        // 已在頂端：再按上一頁即返回（B 語意，呼叫端關覆蓋頁）。
        if (lv_obj_get_scroll_top(s_overlay_scroll) <= 0) {
            return false;
        }
        lv_obj_scroll_by_bounded(s_overlay_scroll, 0, lv_obj_get_height(s_overlay_scroll) - (UiFont()->line_height + UiSy(6)), LV_ANIM_OFF);  // R16 一行重疊
        UpdateOverlayNavButtons();
        return true;
    }
    // 第 5 項：下一頁補底端檢查（與上一頁頂端檢查對稱）——已在底端再按
    // 即不捲動、回傳 false，不翻出空頁。捲動改有界：lv_obj_scroll_by()
    // 不 clamp，單頁答案點下一頁會把內容整個移出視口。
    if (lv_obj_get_scroll_bottom(s_overlay_scroll) <= 0) {
        return false;
    }
    lv_obj_scroll_by_bounded(s_overlay_scroll, 0, -(lv_obj_get_height(s_overlay_scroll) - (UiFont()->line_height + UiSy(6))), LV_ANIM_OFF);
    UpdateOverlayNavButtons();
    return true;
}

void BridgeAttachFullTextButton(lv_obj_t* scr, lv_coord_t body_bottom) {
    if (scr == nullptr || !lv_obj_is_valid(scr)) {
        return;
    }
    if (s_fulltext_btn != nullptr && lv_obj_is_valid(s_fulltext_btn)) {
        return;
    }
    auto* button = lv_button_create(scr);
    lv_obj_remove_style_all(button);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(button, UiSx(160), UiSy(52));
    // 正文區右下角：底緣在正文底（body_bottom，呼叫端傳入 VER - FooterH -
    // PageIndH）之上 8px，高於 PTT 熱區頂緣（VER - 68）32px，點按不會
    // 被熱區吃掉。
    lv_obj_set_pos(button, LV_HOR_RES - UiSx(8) - UiSx(160), body_bottom - UiSy(52) - UiSy(8));
    lv_obj_set_style_bg_color(button, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(button, UiSx(8), 0);
    lv_obj_set_style_border_color(button, UiColorForeground(), 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_text_color(button, UiColorForeground(), 0);
    lv_obj_set_style_text_font(button, UiFont(), 0);
    auto* label = lv_label_create(button);
    lv_label_set_text(label, LangString_BOOK_AI_VIEW_FULL);
    lv_obj_center(label);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, [](lv_event_t*) { BridgeOverlayOpen(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);  // 初始隱藏；有答案 turn 時才顯示
    lv_obj_move_foreground(button);               // 抬到 page_hit／PTT 熱區之上
    s_fulltext_btn = button;
}

void BridgeRefreshFullTextButton() {
    if (s_fulltext_btn == nullptr || !lv_obj_is_valid(s_fulltext_btn)) {
        return;
    }
    // Abel 2026-12-12 定案：〔看全文〕限閱讀語音問會話（含追問輪次，旗標
    // 在會話期間常駐）；一般語音對話即使有答案 turn 也不出現。覆蓋頁開啟、
    // 回對話追問、存成備註路徑不經此守門，不受影響。
    const bool show = BridgeShowFullTextButton(BridgeIsReadingVoiceSession(), Assistant_FlowHasAssistantTurn());
    if (show) {
        // S10：串流可能未結束時改〔看目前內容〕，不宣稱全文；串流停下後
        // 由追加通知／裝置狀態翻轉（PTT 同步刷新）切回〔看全文〕。
        // 文字沒變不重設，避免電子紙局部刷新。
        auto* label = lv_obj_get_child(s_fulltext_btn, 0);
        const char* text = AnswerStreamingLikely() ? LangString_BOOK_AI_VIEW_CURRENT
                                                   : LangString_BOOK_AI_VIEW_FULL;
        if (label != nullptr && std::strcmp(lv_label_get_text(label), text) != 0) {
            lv_label_set_text(label, text);
        }
        lv_obj_remove_flag(s_fulltext_btn, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_fulltext_btn);
    } else {
        lv_obj_add_flag(s_fulltext_btn, LV_OBJ_FLAG_HIDDEN);
    }
}

lv_coord_t BridgeHintBandHeight() {
    // S9＋脈絡卡改版：底部保留帶只剩〔看全文〕鈕帶（鈕高 52＋下距 8，
    // 設計高 60，UiSy 縮放），與 BridgeAttachFullTextButton 的 y 偏移
    // 同一組數字。原底部指示行已由置頂脈絡卡取代。
    return UiSy(52) + UiSy(8);
}

void BridgeNotifyAssistantAppend() {
    if (!s_ctx.reading_voice_session) {
        return;
    }
    s_last_assistant_append_us = esp_timer_get_time();
    if (BridgeOverlayIsOpen()) {
        // S10：快照後有新內容，狀態行即時加尾綴（看門 tick 亦會重算，
        // 此處即時更新不等 1 秒）。
        s_overlay_new_content = true;
        UpdateSessionStatusLine();
    }
    BridgeRefreshFullTextButton();
}

// ── 脈絡卡（Abel 2026-12-13 mockup 定案「依建議進行」）────────────
// 人員條下方邊框卡片：標題「已帶入選取文字」／「已帶入本頁文字」＋
// 節錄（選取上限 5 行／整頁開頭上限 4 行）＋書名小字靠右下，取代
// 原底部指示行（只有書名）。卡片固定不捲走：對話畫面 Create 以
// BridgeContextCardZoneHeight() 內縮字幕 viewport 並下移正文，
// 字幕在卡片下方分頁。卡片下方提示行固定預留一行：會話結束顯示
// 結束文案、重送失敗顯示錯誤行、其餘隱藏，版面不跳動。
// 版面數字（397 設計座標，UiSx/UiSy 縮放）：左右邊距 16、卡片內距
// 左右 12／上下 10、列間距 6、卡片頂距人員條 8、提示行距卡片 6、
// 提示行下距字幕區 8。標題 Emphasis 字體、節錄與書名與提示行
// Caption 字體（25px，兩板型相同）；行高取字體實際 line_height。

static lv_coord_t CardInnerWidth() {
    return LV_HOR_RES - UiSx(32) - UiSx(24);
}

static std::string CardExcerptText() {
    return BridgeNormalizeCardExcerpt(s_ctx.scope_text);
}

// 節錄實際行數：以 Caption 字體在卡片內寬量測正規化節錄的換行
// 高度，夾在 1..上限（選取 5／整頁 4）。量測與標籤排版同一字體
// 同一寬度，行數即標籤實際佔高；超出上限的部分標籤 LONG_DOT
// 截斷加刪節號。
static int CardExcerptLines() {
    const lv_font_t* font = UiFont(UiFontRole::Caption);
    const int max_lines = BridgeCardExcerptMaxLines(s_ctx.has_sel_range);
    if (font == nullptr || font->line_height <= 0) {
        return max_lines;
    }
    const std::string excerpt = CardExcerptText();
    if (excerpt.empty()) {
        return 1;
    }
    lv_point_t size{};
    lv_text_get_size(&size, excerpt.c_str(), font, 0, 0, CardInnerWidth(), LV_TEXT_FLAG_NONE);
    int lines = (size.y + font->line_height - 1) / font->line_height;
    if (lines < 1) {
        lines = 1;
    }
    if (lines > max_lines) {
        lines = max_lines;
    }
    return lines;
}

static lv_coord_t CardHeight() {
    const lv_font_t* title_font = UiFont(UiFontRole::Emphasis);
    const lv_font_t* caption_font = UiFont(UiFontRole::Caption);
    const lv_coord_t title_h = title_font != nullptr ? title_font->line_height : UiSy(32);
    const lv_coord_t caption_h = caption_font != nullptr ? caption_font->line_height : UiSy(32);
    lv_coord_t height = UiSy(10) + title_h + UiSy(6) + CardExcerptLines() * caption_h;
    if (!s_ctx.book_title.empty()) {
        height += UiSy(6) + caption_h;  // 書名列
    }
    height += UiSy(10);
    return height;
}

lv_coord_t BridgeContextCardZoneHeight() {
    if (!s_ctx.reading_voice_session) {
        return 0;
    }
    const lv_font_t* caption_font = UiFont(UiFontRole::Caption);
    const lv_coord_t notice_h = caption_font != nullptr ? caption_font->line_height : UiSy(32);
    // 頂間距 8＋卡片＋提示行間距 6＋提示行＋下間距 8；提示行固定
    // 預留，結束／失敗文案出現時字幕不跳位。
    return UiSy(8) + CardHeight() + UiSy(6) + notice_h + UiSy(8);
}

void BridgeAttachContextCard(lv_obj_t* scr, lv_coord_t body_top) {
    if (scr == nullptr || !lv_obj_is_valid(scr)) {
        return;
    }
    if (s_context_card != nullptr && lv_obj_is_valid(s_context_card)) {
        return;
    }
    const lv_font_t* title_font = UiFont(UiFontRole::Emphasis);
    const lv_font_t* caption_font = UiFont(UiFontRole::Caption);
    const lv_coord_t caption_h = caption_font != nullptr ? caption_font->line_height : UiSy(32);
    const lv_coord_t card_top = body_top + UiSy(8);
    const lv_coord_t card_h = CardHeight();

    auto* card = lv_obj_create(scr);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_HOR_RES - UiSx(32), card_h);
    lv_obj_set_pos(card, UiSx(16), card_top);
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, UiSx(8), 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_shadow_width(card, 0, 0);
    lv_obj_set_style_pad_hor(card, UiSx(12), 0);
    lv_obj_set_style_pad_ver(card, UiSy(10), 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, UiSy(6), 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);   // 不攔截觸控，點按落到 page_hit
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    auto* title = lv_label_create(card);
    lv_label_set_text(title, s_ctx.has_sel_range ? LangString_BOOK_AI_CONTEXT_SELECTION
                                                 : LangString_BOOK_AI_CONTEXT_PAGE);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_height(title, title_font != nullptr ? title_font->line_height : UiSy(32));
    lv_obj_set_style_text_font(title, title_font, 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);

    auto* excerpt = lv_label_create(card);
    lv_label_set_text(excerpt, CardExcerptText().c_str());
    lv_label_set_long_mode(excerpt, LV_LABEL_LONG_DOT);  // 超上限行數截斷加刪節號
    lv_obj_set_width(excerpt, lv_pct(100));
    lv_obj_set_height(excerpt, CardExcerptLines() * caption_h);
    lv_obj_set_style_text_font(excerpt, caption_font, 0);
    lv_obj_set_style_text_color(excerpt, UiColorForeground(), 0);
    lv_obj_clear_flag(excerpt, LV_OBJ_FLAG_CLICKABLE);

    if (!s_ctx.book_title.empty()) {
        auto* book = lv_label_create(card);
        const std::string shown =
            ScreenEllipsizeText("《" + s_ctx.book_title + "》", caption_font, CardInnerWidth());
        lv_label_set_text(book, shown.c_str());
        lv_label_set_long_mode(book, LV_LABEL_LONG_DOT);
        lv_obj_set_width(book, lv_pct(100));
        lv_obj_set_height(book, caption_h);
        lv_obj_set_style_text_align(book, LV_TEXT_ALIGN_RIGHT, 0);  // 書名小字靠右下
        lv_obj_set_style_text_font(book, caption_font, 0);
        lv_obj_set_style_text_color(book, UiColorForeground(), 0);
        lv_obj_clear_flag(book, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);  // 初始隱藏；由刷新函式決定
    s_context_card = card;

    auto* notice = lv_label_create(scr);
    lv_obj_set_size(notice, LV_HOR_RES - UiSx(32), caption_h);
    lv_obj_set_pos(notice, UiSx(16), card_top + card_h + UiSy(6));
    lv_obj_set_style_text_align(notice, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_text_font(notice, caption_font, 0);
    lv_obj_set_style_text_color(notice, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(notice, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(notice, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(notice, 0, 0);
    lv_label_set_long_mode(notice, LV_LABEL_LONG_DOT);
    lv_label_set_text(notice, "");
    lv_obj_clear_flag(notice, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(notice, LV_OBJ_FLAG_HIDDEN);
    s_context_notice_label = notice;
}

void BridgeRefreshContextCard() {
    // S8：裝置狀態轉移先跑（結束後回待命→kEndedIdle；再聆聽／播音→
    // kGone 收掉結束文案），物件無效時狀態機照樣推進。
    const auto device = SystemState::GetInstance().Device();
    const bool listening_or_speaking =
        device == kDeviceStateListening || device == kDeviceStateSpeaking;
    s_context_claim = BridgeContextClaimOnDeviceState(s_context_claim, device == kDeviceStateIdle,
                                                      listening_or_speaking);
    if (s_ctx.reading_voice_session && listening_or_speaking) {
        // 本會話首輪已開始：脈絡注入點（首輪 chat）已過或正在過，
        // 之後不再為失敗／不一致／過期重送（見 BridgeShouldResendContext）。
        s_first_turn_started = true;
    }
    if (s_context_card == nullptr || !lv_obj_is_valid(s_context_card)) {
        return;
    }
    const bool show = ConversationPresentation::IsActive() &&
                      BridgeShowContextCard(BridgeIsReadingVoiceSession(), BridgeOverlayIsOpen());
    if (!show) {
        lv_obj_add_flag(s_context_card, LV_OBJ_FLAG_HIDDEN);
        if (s_context_notice_label != nullptr && lv_obj_is_valid(s_context_notice_label)) {
            lv_obj_add_flag(s_context_notice_label, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    lv_obj_remove_flag(s_context_card, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_context_card);
    if (s_context_notice_label == nullptr || !lv_obj_is_valid(s_context_notice_label)) {
        return;
    }
    const BridgeCardNotice notice = BridgeCardNoticeFor(s_context_claim, s_resend_failed);
    if (notice == BridgeCardNotice::kNone) {
        lv_obj_add_flag(s_context_notice_label, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const char* text = notice == BridgeCardNotice::kEnded
                           ? LangString_BOOK_AI_CONTEXT_ENDED_HINT
                           : LangString_BOOK_AI_CONTEXT_RESEND_FAILED;
    // 文字沒變不重設，避免狀態翻轉時電子紙局部刷新（R15 同款）。
    if (std::strcmp(lv_label_get_text(s_context_notice_label), text) != 0) {
        lv_label_set_text(s_context_notice_label, text);
    }
    lv_obj_remove_flag(s_context_notice_label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_context_notice_label);
}

// ── 脈絡重送 ──────────────────────────────────────────────────────
// 結束狀態按住說話：先重新 POST reading-context（完整文字＋書名＋
// person_id，既有 ReadingAiContextSubmit，Device-Id/Client-Id 雙標頭）
// 再由新會話首輪注入。重送在 PTT 按下當下非同步送出（觸控 PRESSED／
// BOOT 按下，早於 500ms 臂聽閾值），錄音照常開始不等待：POST 與
// 臂聽＋說話＋ASR（約 1.7–1.9 秒）並行，正常情況下在伺服器處理
// 首輪前就位。殘餘競態：極短話語＋POST 特別慢時，首輪可能在脈絡
// 就位前被處理；脈絡隨後就位會留待下一個會話首輪（TTL 300 秒內）
// 或過期，不假裝已注入——失敗時卡片下錯誤行明示。決策本體為純
// 函式 BridgeShouldResendContext。

static const std::string& ContextTextForResend() {
    // scope_text 未超上限時 context_text 留空、直接用 scope_text。
    return s_ctx.context_text.empty() ? s_ctx.scope_text : s_ctx.context_text;
}

static void MaybeResendContext(const char* why);

static void OnResendPoll(lv_timer_t* timer) {
    if (!s_resend_request || !s_resend_request->completed.load(std::memory_order_acquire)) {
        return;
    }
    const bool ok = s_resend_request->ok;
    const std::string sent_person = s_resend_person_id;
    s_resend_request.reset();
    s_resend_person_id.clear();
    if (timer != nullptr) {
        lv_timer_delete(timer);
    }
    if (s_resend_timer == timer) {
        s_resend_timer = nullptr;
    }
    if (!s_ctx.reading_voice_session) {
        return;  // 已離開閱讀會話（BridgeReset 已清狀態），結果丟棄
    }
    if (ok && sent_person == s_ctx.person_id) {
        // 脈絡已就位待首輪注入：宣稱恢復、失敗／不一致清除、TTL 重算。
        s_context_claim = BridgeContextClaim::kClaimed;
        s_resend_failed = false;
        s_person_mismatch = false;
        s_context_posted_us = esp_timer_get_time();
        ESP_LOGI(kBridgeLogTag, "context resend ok");
    } else if (ok) {
        // 在途期間又切換人員：這份脈絡歸屬舊人員，對新人無效，
        // 立即為目前人員再送（不一致旗標仍立著）。
        ESP_LOGI(kBridgeLogTag, "context resend ok for previous person, resending for current");
        MaybeResendContext("person-switch-again");
    } else {
        // 明確失敗：卡片下錯誤行明示，不假裝有脈絡；使用者仍可繼續
        // 無脈絡對話或離開，下一次按住（會話結束後）再試。
        s_resend_failed = true;
        ESP_LOGW(kBridgeLogTag, "context resend failed");
    }
    BridgeRefreshHintBand();
}

static void MaybeResendContext(const char* why) {
    const int64_t now_us = esp_timer_get_time();
    const bool stale = s_context_posted_us > 0 &&
                       now_us - s_context_posted_us > kBridgeContextStaleSec * 1000000LL;
    if (!BridgeShouldResendContext(s_ctx.reading_voice_session, BridgeOverlayIsOpen(),
                                   s_context_claim, s_resend_failed, s_person_mismatch, stale,
                                   s_first_turn_started, s_resend_request != nullptr,
                                   !ContextTextForResend().empty())) {
        return;
    }
    ReadingAiRequest request =
        ReadingAiContextSubmit(ContextTextForResend(), s_ctx.book_title, s_ctx.person_id);
    if (!request) {
        // 未設定／忙碌／參數無效：同重送失敗明示，不靜默假裝有脈絡。
        s_resend_failed = true;
        ESP_LOGW(kBridgeLogTag, "context resend submit failed (%s)", why);
        BridgeRefreshHintBand();
        return;
    }
    s_resend_request = std::move(request);
    s_resend_person_id = s_ctx.person_id;
    s_resend_timer = lv_timer_create(OnResendPoll, 200, nullptr);
    if (s_resend_timer == nullptr) {
        // 無 poll timer 就收不到結果：丟棄請求並明示失敗（POST 本身
        // 可能仍在伺服器端就位，宣稱不因此恢復，下次按住再送覆蓋）。
        s_resend_request.reset();
        s_resend_person_id.clear();
        s_resend_failed = true;
        ESP_LOGW(kBridgeLogTag, "context resend poll timer create failed");
        BridgeRefreshHintBand();
        return;
    }
    ESP_LOGI(kBridgeLogTag, "context resend submitted (%s)", why);
}

void BridgeOnPttPressDown() {
    MaybeResendContext("ptt-press");
}

void BridgeOnPersonResolved(const std::string& person_id) {
    if (!s_ctx.reading_voice_session || person_id == s_ctx.person_id) {
        return;
    }
    // 人員不一致：脈絡鍵含 person_id，舊脈絡注入不到新人員首輪。
    // 更新歸屬並立即重送（切換已重建會話、首輪未開始；入口選人
    // 同理，會話剛啟動）。失敗顯示錯誤行，下一次按住再試。
    ESP_LOGI(kBridgeLogTag, "person changed during reading session, resending context");
    s_ctx.person_id = person_id;
    s_person_mismatch = true;
    s_first_turn_started = false;
    MaybeResendContext("person-switch");
    BridgeRefreshHintBand();
}

void BridgeRefreshHintBand() {
    // 指示帶共用刷新時機（PTT 同步點＋〔回對話追問〕跳回＋待機喚醒）；
    // 先刷脈絡卡（宣稱狀態機在該刷新內推進）。
    BridgeRefreshContextCard();
    // 問候顯隱與脈絡卡同一同步點：閱讀會話全程隱藏問候標題區、
    // 右側直排「長按對話」與三功能區塊，離開閱讀會話回一般對話
    // 才恢復（旗標在 BridgeReset 歸零，刷新點在 UNLOADED 後不再
    // 觸發；重進 Create 以 BridgeIdle*Visible 取初始值）。
    Assistant_SetIdleGreetingVisible(BridgeIdleGreetingVisible());
    Assistant_SetIdleFeaturesVisible(BridgeIdleFeaturesVisible());
    // S10：裝置狀態翻轉（播音結束等）同步〔看全文〕／〔看目前內容〕文案。
    BridgeRefreshFullTextButton();
}
