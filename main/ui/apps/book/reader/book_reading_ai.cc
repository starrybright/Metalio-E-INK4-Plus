#include "ui/apps/book/reader/book_reading_ai.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <string>
#include <vector>
#include <esp_log.h>
#include <lvgl.h>
#include "assets/lang_config.h"  // LangString_BOOK_PAGE_LOAD_FAILED
#include "assets/lang_reader.h"
#include "business/conversation/conversation_presentation.h"
#include "business/conversation/person_store.h"
#include "business/conversation/reading_ai.h"
#include "business/reader/book_ask_retry.h"
#include "business/reader/book_page_progress.h"
#include "business/reader/page_vision_image.h"  // 縮圖快取 miss 背景補解碼
#include "business/reader/reader_types.h"
#include "business/reader/translate_language.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "infra/image/image_decode.h"  // ScaleRasterToFit（頁面縮圖）
#include "ui/apps/book/reader/book_note_editor.h"
#include "ui/apps/book/reader/book_page_image.h"  // AttachPageImageToSlot（頁面縮圖）
#include "ui/apps/book/reader/book_reader_overlay.h"
#include "ui/apps/book/reader/book_selection_ui.h"  // S4：關面板恢復選取
#include "ui/apps/book/reader/book_voice_bridge.h"
#include "ui/common/drawing/font/ui_fonts.h"
#include "ui/common/drawing/ui_theme.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/runtime/haptic_feedback.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"
#include "ui/common/runtime/screen_common_nav.h"
#include "ui/common/widgets/ime/zh_CN/screen_pinyin_input.h"
#include "ui/common/widgets/screen_common.h"
#include "ui/common/widgets/screen_text.h"

static lv_obj_t* s_panel = nullptr;      // 問答覆蓋頁（問題頁與答案頁共用）
static lv_obj_t* s_keyboard_layer = nullptr;  // 第 7 項：鍵盤全屏層（無 padding，鍵盤貼底）
static lv_obj_t* s_scroll = nullptr;     // 答案頁可捲動正文容器
static lv_obj_t* s_answer_label = nullptr;
static lv_obj_t* s_textarea = nullptr;
static lv_obj_t* s_status = nullptr;
static lv_obj_t* s_prev_btn = nullptr;  // 答案頁〔上一頁〕鈕（第 5 項：留存以便單頁隱藏／邊界變灰）
static lv_obj_t* s_next_btn = nullptr;  // 答案頁〔下一頁〕鈕（第 5 項）
static lv_timer_t* s_poll_timer = nullptr;  // 輪詢背景請求完成（比照記憶服務）
static ReadingAiRequest s_pending_request;
static bool s_pending_voice = false;
static bool s_busy = false;        // 已有進行中的請求
static std::string s_scope_text;   // 目前範圍文字（整頁或一段）
static std::string s_book_title;
static std::string s_person_id;
static BookSourceRange s_sel_range;  // P3：選區問答的選取範圍（答案存成備註寫回此處）
static bool s_has_sel_range = false;
static std::string s_last_answer;  // P3：目前答案頁的答案文字（〔存成備註〕用）
static lv_obj_t* s_quick_row = nullptr;   // 問題頁快捷列（翻譯選單定位用）
static lv_obj_t* s_lang_card = nullptr;   // 翻譯目標語言選單卡（read_scr 子物件，浮在面板與鍵盤之上）
static lv_obj_t* s_lang_catcher = nullptr;  // 選單外點按收起的透明全屏攔截層（卡片之下）
static int s_last_translate_lang = -1;    // 上次選的目標語言索引（僅記憶體，-1＝未選過）
static bool s_on_answer_page = false;    // 目前顯示答案頁（關閉分層：答案頁關閉先回問題頁）
static std::string s_custom_question;    // 自訂問題輸入內容（答案頁回問題頁時保留可再問）
static lv_obj_t* s_busy_btns[5] = {};    // R4：載入中變灰禁用的按鈕（快捷三顆＋送出＋語音問）
static lv_obj_t* s_save_note_btn = nullptr;  // R6：答案頁〔存成備註〕鈕（已存狀態）
static lv_obj_t* s_progress_label = nullptr;  // R16：答案頁翻頁進度（約 x/y 頁）
static std::string s_last_question;      // R5：目前答案對應的問題（答案頁回顯）
static std::string s_saved_answer;       // R6：已存成備註的答案文字（同答案不重存）
static BookAskRetry s_retry;             // S12：上一題記錄（失敗後重送原樣）
static const char* s_last_error = nullptr;  // S12：上一題錯誤文案（狀態行常駐，語言字串指標）
static lv_obj_t* s_resend_btn = nullptr;    // S12：〔重送上一題〕鈕（失敗才顯示）
static lv_obj_t* s_close_btn = nullptr;     // 問題頁〔關閉〕鈕（語音交接鎖定用）
static bool s_voice_handoff_pending = false;  // 語音交接中：保留傳輸中面板等對話介面
static lv_timer_t* s_voice_handoff_timer = nullptr;  // 交接看門（導覽被取消時解鎖）
static int s_voice_handoff_ticks = 0;
static bool s_page_mode = false;  // 頁面圖整頁問（當前頁圖片直送 vision，無文字層）
static ReadingAiPageRef s_page_ref;  // 頁面圖參照（書路徑／格式／條目／全書頁序）
static RasterImage s_page_thumb;  // 問題頁頁面縮圖（L8 快取幀縮小，面板重建時複製）
static lv_obj_t* s_thumb_slot = nullptr;  // 目前問題頁縮圖槽位（面板重建時更新）
static uint32_t s_thumb_generation = 0;   // 縮圖背景解碼代次（關面板／換頁作廢舊結果）
static bool s_thumb_pending = false;      // 目前代次已有背景解碼在跑
static std::string s_thumb_failed_key;    // 本輪解碼失敗的頁面鍵（不重試，避免重建面板反覆解）

static std::string PageThumbKey(const ReadingAiPageRef& ref) {
    return ref.book_path + "\n" + ref.href;
}

static void ResetPageMode() {
    s_page_mode = false;
    s_page_ref = ReadingAiPageRef{};
    s_page_thumb.Reset();
    std::vector<uint8_t>().swap(s_page_thumb.pixels);
    s_thumb_slot = nullptr;
    ++s_thumb_generation;  // 在跑的背景解碼結果作廢
    s_thumb_pending = false;
    s_thumb_failed_key.clear();
}

static void OpenPanel();
static void SubmitTextAsk(const std::string& question);  // S12：重送鈕回呼用
static void SubmitVoiceAsk();                            // S12：重送鈕回呼用
static void BackToQuestionPage();  // 答案頁關閉／返回：回問題頁（定義在 OpenPanel 後）
static void DeleteKeyboardLayer();  // 第 7 項：刪鍵盤全屏層（定義在 AttachPanelDeleteGuard 後）
static void CloseTranslateLangCard();  // 翻譯選單收起（定義在翻譯選單段）
static void ShowAskError(const char* text);  // S12：交接看門失敗解鎖用（定義在 SetBusy 後）

static void StopVoiceHandoffWatchdog() {
    if (s_voice_handoff_timer != nullptr) {
        lv_timer_delete(s_voice_handoff_timer);
        s_voice_handoff_timer = nullptr;
    }
    s_voice_handoff_ticks = 0;
}

static void StopPoll() {
    if (s_poll_timer != nullptr) {
        lv_timer_delete(s_poll_timer);
        s_poll_timer = nullptr;
    }
    s_pending_request.reset();
}

// restore_selection：S4 關閉回閱讀頁恢復進問 AI 前的選取（文字
// 路徑）。語音成功轉對話介面傳 false——選取暫存保留，等回書
// 重開完成再恢復；離開閱讀器亦傳 false（暫存另行丟棄）。
static void ClosePanel(bool restore_selection = true, bool force_handoff = false) {
    // 語音交接中不拆面板：傳輸中畫面保留到對話介面就緒直接交接，
    // 中間不畫閱讀頁（比照升級交接 overlay 原則）。一般關閉／返回
    // 在此期間忽略；導覽真正執行前的離開清理以 force_handoff 強制。
    if (s_voice_handoff_pending && !force_handoff) {
        return;
    }
    s_voice_handoff_pending = false;
    StopVoiceHandoffWatchdog();
    s_busy = false;
    StopPoll();
    // S6：面板程式關閉（離開閱讀器等）時取消附加／取代確認框，
    // 不留孤兒框；返回鍵路徑框在更上層，已先被取消、此處 no-op。
    BookNoteEditorCancelAiConfirmDialog();
    // 翻譯選單卡與攔截層掛 read_scr（非面板子樹），關面板前先收起，
    // 否則面板刪了選單還浮在閱讀畫面上。
    CloseTranslateLangCard();
    // 第 7 項：先刪鍵盤層（鍵盤 DELETE 回呼會拆 textarea 事件，此時
    // textarea 還活著），再刪面板；順序反了會對已刪的 textarea 操作。
    DeleteKeyboardLayer();
    if (s_panel != nullptr && lv_obj_is_valid(s_panel)) {
        lv_obj_delete(s_panel);
    }
    s_panel = s_keyboard_layer = s_scroll = s_answer_label = s_textarea = s_status = s_prev_btn = s_next_btn =
        s_quick_row = s_lang_card = s_save_note_btn = s_progress_label = s_resend_btn = s_close_btn = nullptr;
    s_thumb_slot = nullptr;
    for (auto*& btn : s_busy_btns) btn = nullptr;
    s_retry.Clear();  // S12：重送狀態不跨工作階段
    s_last_error = nullptr;
    s_scope_text.clear();
    s_book_title.clear();
    s_person_id.clear();
    s_sel_range = BookSourceRange{};
    s_has_sel_range = false;
    s_last_answer.clear();
    s_on_answer_page = false;
    s_custom_question.clear();
    s_last_question.clear();
    s_saved_answer.clear();
    ResetPageMode();
    if (restore_selection) {
        // S4：同書同頁才恢復選取（編輯器入口／整頁問無暫存，no-op；
        // 編輯器還在下方時暫存不存在，不會在編輯器上冒出選取列）。
        BookSelectionRestoreAfterAskAi();
    }
    RequestRenderReaderPage();  // 回到原頁，頁面位置不變
}

bool BookReadingAiIsOpen() {
    return s_panel != nullptr && lv_obj_is_valid(s_panel);
}

bool BookReadingAiCanOpenOrToast() {
    if (BookReadingAiIsOpen()) {
        ESP_LOGW(TAG, "reading-ai open: panel already open, ignored");
        ScreenShowToast(LangString_BOOK_AI_BUSY);
        return false;
    }
    if (!ReadingAiConfigured()) {
        ScreenShowToast(LangString_BOOK_AI_NOT_CONFIGURED);
        return false;
    }
    return true;
}

void BookReadingAiClose(bool restore_selection, bool force_handoff) {
    if (s_voice_handoff_pending && !force_handoff) {
        return;  // 交接中保留傳輸中面板，見 ClosePanel
    }
    if (s_panel == nullptr && !s_busy && s_poll_timer == nullptr) {
        CloseTranslateLangCard();  // 面板已不在但選單孤兒時一併清掉
        return;
    }
    ClosePanel(restore_selection, force_handoff);
}

/**
 * @brief 面板掛 LV_EVENT_DELETE 自清（89.35，與選區動作列同款做法）。
 *
 * 面板本體若被外部刪樹（如 ScreenLoadReplace 刪舊畫面），s_panel 在此歸空，
 * 不再懸空。ClosePanel() 經 lv_obj_delete 刪面板時也會走這裡，先歸空再由
 * ClosePanel() 續清其餘指標，兩邊冪等。
 */
static void AttachPanelDeleteGuard() {
    lv_obj_add_event_cb(
        s_panel,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_panel) {
                s_panel = nullptr;
                // 面板被外部刪樹：交接鎖與看門一併清，不留卡住狀態。
                s_voice_handoff_pending = false;
                StopVoiceHandoffWatchdog();
            }
        },
        LV_EVENT_DELETE, nullptr);
}

/**
 * @brief 第 7 項：鍵盤全屏層——無 padding 的透明容器，鍵盤改掛此層。
 *
 * 根因：鍵盤卡片 FLOATING + LV_ALIGN_BOTTOM_MID，對齊以父容器 content
 * 區（扣 padding 後）計算；問答面板 pad_all = UiSx(16) 使鍵盤左右各縮
 * 23px、底部留空 23px。書架搜尋鍵盤掛在無 padding 全屏遮罩下貼齊四邊。
 * 本層比照書架遮罩：remove_style_all、100%×100%、不設 padding、不接
 * 點擊（只讓鍵盤子樹接點擊）；掛在 read_scr 下、面板之後建，鍵盤畫在
 * 面板之上。不可直接掛 read_scr，否則刪面板時鍵盤不會跟著刪。
 * 刪層路徑與面板同款：DELETE 自清 + ClosePanel 先刪層再刪面板 +
 * ClearStalePanel 清孤層，三邊冪等。
 */
static void AttachKeyboardLayerDeleteGuard() {
    lv_obj_add_event_cb(
        s_keyboard_layer,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_keyboard_layer) {
                s_keyboard_layer = nullptr;
            }
        },
        LV_EVENT_DELETE, nullptr);
}

static void DeleteKeyboardLayer() {
    if (s_keyboard_layer != nullptr && lv_obj_is_valid(s_keyboard_layer)) {
        lv_obj_delete(s_keyboard_layer);
    }
    s_keyboard_layer = nullptr;
}

static lv_obj_t* CreateKeyboardLayer() {
    auto& st = Book_State();
    if (st.reader.read_scr == nullptr || !lv_obj_is_valid(st.reader.read_scr)) {
        return nullptr;
    }
    auto* layer = lv_obj_create(st.reader.read_scr);
    if (layer == nullptr) {
        return nullptr;
    }
    s_keyboard_layer = layer;
    AttachKeyboardLayerDeleteGuard();
    lv_obj_remove_style_all(layer);
    lv_obj_set_size(layer, lv_pct(100), lv_pct(100));
    lv_obj_set_pos(layer, 0, 0);
    lv_obj_set_style_bg_opa(layer, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_SCROLLABLE);
    return layer;
}

/**
 * @brief 縱深防禦：面板指標殘留但 LVGL 物件已失效時，先清掉全部殘留指標。
 *
 * 正常路徑 DELETE 回呼已歸空，此處只防萬一；殘留子物件指標皆為面板子樹，
 * 隨面板一併失效，故一次清空。
 */
static void ClearStalePanel() {
    if (s_panel != nullptr && !lv_obj_is_valid(s_panel)) {
        ESP_LOGW(TAG, "reading-ai open: stale panel, clearing");
        StopPoll();
        s_busy = false;
        // 翻譯選單卡／攔截層掛 read_scr、不隨面板刪，一併清掉防孤兒。
        CloseTranslateLangCard();
        // 第 7 項：面板被外部刪樹時，鍵盤層是 read_scr 下的兄弟節點、不會
        // 跟著刪，須一併清掉，否則鍵盤孤兒殘留。
        DeleteKeyboardLayer();
        s_voice_handoff_pending = false;
        StopVoiceHandoffWatchdog();
        s_panel = s_scroll = s_answer_label = s_textarea = s_status = s_prev_btn = s_next_btn = s_quick_row =
        s_lang_card = s_save_note_btn = s_progress_label = s_resend_btn = s_close_btn = nullptr;
        s_thumb_slot = nullptr;
        for (auto*& btn : s_busy_btns) btn = nullptr;
        s_retry.Clear();  // S12：面板被外部刪樹，重送狀態一併清
        s_last_error = nullptr;
        // 前一輪選區／答案殘留不可漏進下一輪答案頁（否則整頁問答也出現〔存成備註〕）。
        s_sel_range = BookSourceRange{};
        s_has_sel_range = false;
        s_last_answer.clear();
        s_on_answer_page = false;
        s_custom_question.clear();
        ResetPageMode();
    } else if (s_panel == nullptr && s_keyboard_layer != nullptr) {
        // 第 7 項：面板已不在、鍵盤層孤兒（例如上輪異常路徑），一併清掉。
        DeleteKeyboardLayer();
    } else if (s_keyboard_layer != nullptr && !lv_obj_is_valid(s_keyboard_layer)) {
        s_keyboard_layer = nullptr;
    }
    if (s_panel == nullptr && (s_lang_card != nullptr || s_lang_catcher != nullptr)) {
        // 面板已被外部刪樹但選單卡／攔截層還在 read_scr 上：清孤兒。
        CloseTranslateLangCard();
    }
}

/** @brief P3：答案〔存成備註〕：答案寫入該選取的 note（source=ai）。
 *
 * U6（89.36，Abel 2026-12-11 定案）：存完留在答案頁，不關頁，與橋接
 * 覆蓋頁行為統一（book_voice_bridge.cc OnSaveAnswerAsNote 同款寫法）。
 * 寫盤走 BookNoteEditorSaveAiAnswer() 背景任務；成功 → Toast「已存成備註」；
 * 失敗 → 什麼都不做，失敗提示沿用 ApplyNoteSave 的現有機制（錯誤字串／
 * BOOK_SEL_SAVE_FAILED）。不碰面板／選取：答案文字還在、可重複存（同範圍
 * Update）、關閉分層下按關閉回問題頁可再問。
 * 註：ApplyNoteSave 成功時會先 Toast 一次 BOOK_SEL_NOTE_SAVED（「備註已
 * 儲存」），隨後才呼叫本回呼；ScreenShowToast 會立刻刪掉舊 Toast 再建新
 * 的，兩次呼叫在同一個 LVGL 任務處理內、尚未刷新電子紙，使用者實際只
 * 看到「已存成備註」。 */
static void OnSaveAnswerAsNote() {
    if (!s_has_sel_range || s_last_answer.empty()) {
        return;
    }
    const BookSourceRange range = s_sel_range;
    const std::string excerpt = s_scope_text;
    const std::string answer = s_last_answer;
    BookNoteEditorSaveAiAnswer(range, excerpt, answer,
                               [answer](bool ok, bool note_truncated, bool excerpt_truncated) {
        if (!ok) {
            return;
        }
        if (note_truncated) {
            // S7(a)：只存入前段——Toast 明示且不禁用按鈕、不記已存，
            // 使用者知道存的不是完整答案（再按一次為同範圍 Update）。
            ScreenShowToast(LangString_BOOK_SEL_NOTE_TRUNCATED_SAVED);
            return;
        }
        // R6：已存狀態——按鈕改字「已存成備註」並變灰，不靠 Toast 判斷。
        s_saved_answer = answer;
        if (s_save_note_btn != nullptr && lv_obj_is_valid(s_save_note_btn)) {
            auto* label = lv_obj_get_child(s_save_note_btn, 0);
            if (label != nullptr) {
                lv_label_set_text(label, LangString_BOOK_AI_NOTE_SAVED);
            }
            BookReadingAiSetSavedNoteButtonState(s_save_note_btn);
        }
        // S7(c)：摘錄截斷也要明示，不被「已存成備註」蓋掉。
        ScreenShowToast(excerpt_truncated ? LangString_BOOK_SEL_EXCERPT_TRUNCATED_SAVED
                                          : LangString_BOOK_AI_NOTE_SAVED);
    });
}

static lv_obj_t* AiButton(lv_obj_t* parent, const char* text, lv_event_cb_t cb, void* user_data = nullptr) {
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
    // 第 5 項：變灰看得出無效——LV_STATE_DISABLED 時整顆鈕以半透明呈現
    // （BridgeButton 同款寫法）；LVGL 的 DISABLED 狀態本身就不派發點按。
    lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);
    auto* label = lv_label_create(button);
    lv_label_set_text(label, text);
    // 標籤明設 UI 字型（台北黑體 Body）：只設按鈕本體會被 read_scr
    // 繼承來的閱讀字型蓋過，快捷鈕曾呈現宋體、與其他 UI 不一致。
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_center(label);
    // 尺寸確定後依實際字型適配標籤（放得下維持原字級，過寬縮至
    // caption），底部列標籤不再被按鈕邊框硬裁切。
    lv_obj_add_event_cb(button, ScreenFitButtonLabelOnSize, LV_EVENT_SIZE_CHANGED, label);
    HapticAttachClick(button);
    lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, user_data);
    return button;
}

void BookReadingAiSetSavedNoteButtonState(lv_obj_t* button) {
    if (button == nullptr || !lv_obj_is_valid(button)) {
        return;
    }
    // 純文字呈現：去邊框、背景透明、半透明變灰＋禁用。電子紙上
    // 只靠 DISABLED 半透明與可按狀態太接近，必須一眼可辨。
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);
    lv_obj_add_state(button, LV_STATE_DISABLED);
    auto* label = lv_obj_get_child(button, 0);
    if (label != nullptr && lv_obj_get_content_width(button) > 0) {
        ScreenFitLabel(label, lv_obj_get_content_width(button), lv_obj_get_content_height(button));
        lv_obj_center(label);
    }
    lv_obj_invalidate(button);
}

/**
 * @brief S13：翻頁進度標籤（答案頁／語音覆蓋頁共用）。
 *
 * 寬度以兩位數頁碼（88/88）量測固定，位數變化不再推擠同列按鈕；
 * 文字置中、超寬裁切。單頁時文字清空但保留固定寬空位（視覺上
 * 隱藏進度，按鈕列寬度不跳動）。
 */
lv_obj_t* BookReadingAiAddProgressLabel(lv_obj_t* row) {
    auto* progress = lv_label_create(row);
    lv_label_set_text(progress, "");
    lv_label_set_long_mode(progress, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(progress, UiFont(), 0);
    lv_obj_set_style_text_color(progress, UiColorForeground(), 0);
    lv_obj_set_style_text_align(progress, LV_TEXT_ALIGN_CENTER, 0);
    char widest[32];
    std::snprintf(widest, sizeof(widest), LangString_BOOK_AI_PAGE_PROGRESS_FMT, 88, 88);
    lv_obj_set_width(progress, ScreenMeasureTextWidth(UiFont(), widest));
    return progress;
}

/** @brief S13：依捲動位置更新進度標籤（計算走 BookComputePageProgress）。 */
void BookReadingAiUpdateProgressLabel(lv_obj_t* progress, lv_obj_t* scroll) {
    if (progress == nullptr || !lv_obj_is_valid(progress) || scroll == nullptr ||
        !lv_obj_is_valid(scroll)) {
        return;
    }
    const lv_coord_t step =
        std::max<lv_coord_t>(1, lv_obj_get_height(scroll) - (UiFont()->line_height + UiSy(6)));
    const BookPageProgress page = BookComputePageProgress(lv_obj_get_scroll_top(scroll),
                                                          lv_obj_get_scroll_bottom(scroll), step);
    char buf[32] = "";
    if (page.show) {
        std::snprintf(buf, sizeof(buf), LangString_BOOK_AI_PAGE_PROGRESS_FMT, page.current, page.total);
    }
    if (std::strcmp(lv_label_get_text(progress), buf) != 0) {
        lv_label_set_text(progress, buf);
    }
}

static void SetAnswerNavButtonState(lv_obj_t* button, bool enabled) {
    if (button == nullptr || !lv_obj_is_valid(button)) {
        return;
    }
    lv_obj_set_style_opa(button, LV_OPA_50, LV_STATE_DISABLED);
    if (enabled) {
        lv_obj_remove_state(button, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(button, LV_STATE_DISABLED);
    }
}

// 答案翻頁鈕共用更新：can_prev ＝ 頂端還有內容（scroll_top > 0）；
// can_next ＝ 底端還有內容（scroll_bottom > 0）；兩者皆為 0 即只有
// 一頁，隱藏兩顆翻頁鈕。判據與 settings_common.cc 的無捲動檢查
// （scroll_top + scroll_bottom <= 0）同款，狀態計算走純函式
// BookComputeAnswerNavState（主機可測）。
void BookReadingAiUpdateAnswerNavButtons(lv_obj_t* prev, lv_obj_t* next, lv_obj_t* progress, lv_obj_t* scroll) {
    if (scroll == nullptr || !lv_obj_is_valid(scroll)) {
        return;
    }
    const BookAnswerNavState nav =
        BookComputeAnswerNavState(lv_obj_get_scroll_top(scroll), lv_obj_get_scroll_bottom(scroll));
    // 單頁隱藏整個翻頁列：面板 flex 讓答案捲動區擴高，底部動作列
    // 仍釘底不跳位；翻頁列與動作列分列後，存成備註／回問題頁有
    // 足夠寬度，標籤不裁切（舊版四鈕同列每顆僅約 109px）。
    if (prev != nullptr && lv_obj_is_valid(prev)) {
        if (auto* nav_row = lv_obj_get_parent(prev); nav_row != nullptr) {
            if (nav.show) {
                lv_obj_clear_flag(nav_row, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(nav_row, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    SetAnswerNavButtonState(prev, nav.can_prev);
    SetAnswerNavButtonState(next, nav.can_next);
    // R16＋S13：進度指示（估算，標「約」）；捲到底 current=total、
    // 單頁不顯示（BookComputePageProgress，固定寬標籤見 AddProgressLabel）。
    BookReadingAiUpdateProgressLabel(progress, scroll);
}

static void UpdateAnswerNavButtons() {
    BookReadingAiUpdateAnswerNavButtons(s_prev_btn, s_next_btn, s_progress_label, s_scroll);
}

/**
 * @brief 選取原文區塊（問題頁／答案頁／語音橋接覆蓋頁共用，見標頭）。
 *
 * 呈現比照備註編輯器摘錄標籤：多行換行、行距 UiSy(6)、高度跟著內容
 * 長，不截斷、不加「…」（Abel 2026-12-11 定案 A＋規格微調，取代 89.37
 * 第 4 項的單行截斷）。限高只是超長選取的保險，max_lines 由呼叫端依
 * 該頁版面給定（問題頁 4 行：底部 516px 鍵盤覆蓋下，快捷列／自訂問題
 * 輸入框／動作列／狀態行全留在鍵盤上方的最大值；答案頁 12 行、語音
 * 覆蓋頁 9 行：答案捲動區仍保留約 400px 以上）。未超限高時區塊依實際
 * 行數縮小不佔空位；超過才在區塊內捲動看完全文。捲動關彈性／慣性／
 * 鏈式傳播（電子紙拖捲不彈跳、不把捲動傳給面板；第 2 項動作列下移即
 * 彈性超捲所致）；未超高時連 SCROLLABLE 一併關，避免無內容可捲還能拖動。
 *
 * S13 flex_fill（問題頁／備註編輯器）：區塊 flex_grow 吃掉面板剩餘
 * 高度（max_lines 不再決定高度），下方按鈕列釘在鍵盤正上方不隨摘錄
 * 行數漂移；內容超過分得高度時區塊內捲動。呼叫端面板高度須先定死
 * （螢幕高－鍵盤首選高），否則 grow 無剩餘可吃。
 */
lv_obj_t* BookReadingAiAddSelectedTextBlock(lv_obj_t* panel, const std::string& text, int max_lines,
                                            bool with_prefix, bool flex_fill) {
    if (panel == nullptr || text.empty()) {
        return nullptr;
    }
    const lv_font_t* font = UiFont();
    auto* block = lv_obj_create(panel);
    lv_obj_remove_style_all(block);
    lv_obj_set_width(block, lv_pct(100));
    lv_obj_set_style_bg_opa(block, LV_OPA_TRANSP, 0);
    // R10：備註編輯器摘錄共用本區塊（with_prefix=false：不加「選取原文：」與引號）。
    const std::string display =
        with_prefix ? std::string(LangString_BOOK_AI_SELECTED_TEXT) + "「" + text + "」" : text;
    auto* label = lv_label_create(block);
    lv_label_set_text(label, display.c_str());
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, lv_pct(100));
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_line_space(label, UiSy(6), 0);  // 同備註摘錄標籤行距
    // 先以限高建置並強制排版量出 label 實際高度，再收區塊高度：
    // 未超高＝實際高度（不佔空位），超高＝限高＋區塊內捲動。
    const lv_coord_t line_space = UiSy(6);
    const lv_coord_t cap = static_cast<lv_coord_t>(font->line_height * max_lines +
                                                   line_space * (max_lines - 1));
    lv_obj_set_height(block, cap);
    lv_obj_update_layout(block);
    const lv_coord_t natural = lv_obj_get_height(label);
    lv_obj_clear_flag(block, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLL_ELASTIC |
                                                        LV_OBJ_FLAG_SCROLL_MOMENTUM |
                                                        LV_OBJ_FLAG_SCROLL_CHAIN));
    if (flex_fill) {
        // S13：高度由 flex 分配（基礎高 0＋grow），內容超出即區塊內捲動；
        // 分得高度大於內容時捲動範圍為 0，拖動無作用、不傳給面板。
        lv_obj_set_height(block, 0);
        lv_obj_set_flex_grow(block, 1);
        lv_obj_set_scroll_dir(block, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(block, LV_SCROLLBAR_MODE_AUTO);
    } else if (natural > cap) {
        lv_obj_set_scroll_dir(block, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(block, LV_SCROLLBAR_MODE_AUTO);
    } else {
        lv_obj_set_height(block, natural);
        lv_obj_clear_flag(block, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(block, LV_SCROLLBAR_MODE_OFF);
    }
    auto* divider = lv_obj_create(panel);
    lv_obj_remove_style_all(divider);
    lv_obj_set_width(divider, lv_pct(100));
    lv_obj_set_height(divider, 1);
    lv_obj_set_style_bg_color(divider, UiColorForeground(), 0);
    lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    return block;
}

/**
 * @brief 第 4 項：選區問答才顯示選取原文（問題頁與答案頁共用守門）。
 *
 * 只在選區問答（s_has_sel_range）且選取文字非空時建立；整頁問答
 * （BookReadingAiOpen）絕對不顯示。文字取進問答頁當下傳入的 s_scope_text，
 * 不回頭用 s_sel_range 向頁面重取（選區已由 BookSelectionExit() 退出，
 * 頁面狀態不可靠）。
 */
static void AddSelectedTextLine(lv_obj_t* panel, int max_lines, bool flex_fill = false) {
    if (!s_has_sel_range || s_scope_text.empty()) {
        return;
    }
    BookReadingAiAddSelectedTextBlock(panel, s_scope_text, max_lines, true, flex_fill);
}

static const char* ErrorText(ReadingAiError error) {
    switch (error) {
        case ReadingAiError::kNotConfigured:
            return LangString_BOOK_AI_NOT_CONFIGURED;
        case ReadingAiError::kBusy:
            return LangString_BOOK_AI_BUSY;
        case ReadingAiError::kEmpty:
            return LangString_BOOK_AI_NO_ANSWER;
        case ReadingAiError::kServer:
            return LangString_BOOK_AI_SERVER_ERROR;  // R14：不誤導使用者查自己的網路
        case ReadingAiError::kTimeout:
            return LangString_BOOK_AI_TIMEOUT;
        case ReadingAiError::kPageUnsupported:
            return LangString_BOOK_AI_PAGE_FORMAT_UNSUPPORTED;
        case ReadingAiError::kPageTooLarge:
            return LangString_BOOK_AI_PAGE_TOO_LARGE;
        case ReadingAiError::kPageLoadFailed:
            return LangString_BOOK_PAGE_LOAD_FAILED;
        case ReadingAiError::kNetwork:
        case ReadingAiError::kNone:
        default:
            return LangString_BOOK_AI_OFFLINE;
    }
}

static void SetBusy(bool busy, const char* status) {
    s_busy = busy;
    if (s_status != nullptr && lv_obj_is_valid(s_status)) {
        lv_label_set_text(s_status, status != nullptr ? status : "");
    }
    // R4＋S12：載入中快捷／送出／語音問變灰（關閉保留可用，可取消等待），
    // 使用者分得清忙碌與沒按到。不用 LV_STATE_DISABLED——LVGL 對禁用
    // 物件不派發點按，「詢問中，請稍候」Toast 永遠觸發不到；改視覺
    // 半透明、保留點按，由 Submit*／選單入口的 s_busy 守門 Toast 回應。
    for (auto* btn : s_busy_btns) {
        if (btn == nullptr || !lv_obj_is_valid(btn)) {
            continue;
        }
        lv_obj_set_style_opa(btn, busy ? LV_OPA_50 : LV_OPA_COVER, 0);
    }
    if (busy && s_resend_btn != nullptr && lv_obj_is_valid(s_resend_btn)) {
        lv_obj_add_flag(s_resend_btn, LV_OBJ_FLAG_HIDDEN);  // 送出中不顯示重送
    }
}

/**
 * @brief S12：錯誤常駐狀態行＋〔重送上一題〕，不再只剩 3 秒 Toast。
 *
 * 文案沿用 R14 分流（ErrorText）；Toast 照舊即時提示，狀態行保留
 * 同文案直到下一題送出，錯過 Toast 也看得出失敗原因並可一鍵重送
 * 同一題（翻譯語言／快捷／自訂問題／語音問原樣，見 BookAskRetry）。
 */
static void ShowAskError(const char* text) {
    s_retry.MarkFailed();
    s_last_error = text;
    SetBusy(false, text);
    if (s_resend_btn != nullptr && lv_obj_is_valid(s_resend_btn) && s_retry.CanResend(s_busy)) {
        lv_obj_clear_flag(s_resend_btn, LV_OBJ_FLAG_HIDDEN);
    }
    ScreenShowToast(text);
}

// 語音交接鎖定：傳輸中面板保留，關閉鈕與輸入框禁用（快捷／送出／
// 語音問已由 SetBusy 變灰守門），避免交接空檔拆面板閃回閱讀頁。
static void SetVoiceHandoffLocked(bool locked) {
    if (s_close_btn != nullptr && lv_obj_is_valid(s_close_btn)) {
        lv_obj_set_style_opa(s_close_btn, LV_OPA_50, LV_STATE_DISABLED);
        if (locked) {
            lv_obj_add_state(s_close_btn, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(s_close_btn, LV_STATE_DISABLED);
        }
    }
    if (s_textarea != nullptr && lv_obj_is_valid(s_textarea)) {
        if (locked) {
            lv_obj_add_state(s_textarea, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(s_textarea, LV_STATE_DISABLED);
        }
    }
}

// 交接看門：導覽正常執行時離開清理會強制關面板並停看門；若導覽被
// 取消（待機狀態改變、來源畫面已換等）或長時間未執行，逾時解鎖回
// 問題頁並取消待處理導覽，不留卡住的傳輸中畫面。
static void OnVoiceHandoffWatchdog(lv_timer_t*) {
    if (!s_voice_handoff_pending) {
        StopVoiceHandoffWatchdog();
        return;
    }
    if (s_panel == nullptr || !lv_obj_is_valid(s_panel) || ConversationPresentation::IsActive()) {
        s_voice_handoff_pending = false;
        StopVoiceHandoffWatchdog();
        return;
    }
    if (++s_voice_handoff_ticks < 40) {  // 40 × 500ms ＝ 20 秒
        return;
    }
    ESP_LOGW(TAG, "voice handoff timeout, unlocking question panel");
    s_voice_handoff_pending = false;
    StopVoiceHandoffWatchdog();
    ScreenCommon_CancelPendingNavigation();
    BridgeReset();
    SetVoiceHandoffLocked(false);
    ShowAskError(LangString_BOOK_AI_OFFLINE);
}

static void ApplyAskResult(const ReadingAiRequest& request, bool voice) {
    if (s_panel == nullptr || !lv_obj_is_valid(s_panel)) {
        return;
    }
    const bool ok = request && request->completed.load() && request->ok;
    if (voice) {
        if (!ok) {
            ShowAskError(request ? ErrorText(request->error) : LangString_BOOK_AI_OFFLINE);
            return;
        }
        if (ConversationPresentation::IsActive()) {
            // 對話介面已在前台（異常競態）：不接手、不導覽，留在問題頁。
            ShowAskError(LangString_BOOK_AI_OFFLINE);
            return;
        }
        s_retry.MarkSucceeded();
        // D4 接手點（89.36）：離開清理會清 s_sel_range，必須先把選取
        // 拷貝進 BridgeContext，否則語音問答的〔存成備註〕永遠拿不到範圍。
        BridgeCaptureFromReadingAi(s_sel_range, s_has_sel_range, s_scope_text, s_book_title, s_person_id);
        // 交接不閃回閱讀頁（Abel 實機回報）：舊路徑先 ClosePanel()
        // 拆面板並排閱讀頁重繪，再經 urgent 佇列開對話介面，中間
        // commit 出閱讀頁。改為保留傳輸中面板＋鍵盤（全屏覆蓋）並
        // 鎖定操作，同步請求導覽；導覽延後執行期間面板不拆、不畫
        // 閱讀頁，真正執行時離開清理與對話建屏在同一呼叫堆疊完成，
        // 直接交接。選取／整頁／備註編輯器三入口皆匯入此處。
        s_voice_handoff_pending = true;
        s_voice_handoff_ticks = 0;
        s_voice_handoff_timer = lv_timer_create(OnVoiceHandoffWatchdog, 500, nullptr);
        if (s_voice_handoff_timer == nullptr) {
            s_voice_handoff_pending = false;
            BridgeReset();
            ShowAskError(LangString_BOOK_AI_OFFLINE);
            return;
        }
        SetBusy(true, LangString_BOOK_AI_SENDING);
        SetVoiceHandoffLocked(true);
        if (!OpenAssistantFromReaderAsync(nullptr) && s_panel != nullptr && lv_obj_is_valid(s_panel)) {
            // 導覽未被接納（對話已在前台的競態）：解鎖留問題頁。
            s_voice_handoff_pending = false;
            StopVoiceHandoffWatchdog();
            BridgeReset();
            SetVoiceHandoffLocked(false);
            ShowAskError(LangString_BOOK_AI_OFFLINE);
        }
        return;
    }
    if (!ok) {
        ShowAskError(request ? ErrorText(request->error) : LangString_BOOK_AI_OFFLINE);
        return;
    }
    s_retry.MarkSucceeded();
    // 文字問答成功：換成答案覆蓋頁。
    const std::string answer = request->answer;
    s_last_answer = answer;
    SetBusy(false, "");
    // 關閉分層（Abel 2026-12-11 定案 A）：答案頁關閉先回問題頁再問，
    // 自訂問題輸入內容先保存，回問題頁還原（可改字再送或換快捷問）。
    if (s_textarea != nullptr && lv_obj_is_valid(s_textarea)) {
        const char* typed = lv_textarea_get_text(s_textarea);
        s_custom_question = typed != nullptr ? typed : "";
    }
    // 第 7 項：答案頁沒有鍵盤，問題頁的鍵盤層須先刪，否則殘留蓋住答案頁。
    DeleteKeyboardLayer();
    if (s_panel != nullptr && lv_obj_is_valid(s_panel)) {
        lv_obj_delete(s_panel);
    }
    s_panel = s_scroll = s_answer_label = s_textarea = s_status = s_prev_btn = s_next_btn = s_quick_row =
        s_lang_card = s_save_note_btn = s_progress_label = s_resend_btn = s_close_btn = nullptr;
    s_thumb_slot = nullptr;
    for (auto*& btn : s_busy_btns) btn = nullptr;
    s_on_answer_page = true;
    auto& st = Book_State();
    if (st.reader.read_scr == nullptr || !lv_obj_is_valid(st.reader.read_scr)) {
        return;
    }
    auto* panel = lv_obj_create(st.reader.read_scr);
    s_panel = panel;
    AttachPanelDeleteGuard();
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(panel, 0, 0);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(panel, UiFont(), 0);  // 阻斷 read_scr 閱讀字型繼承
    lv_obj_set_style_pad_all(panel, UiSx(16), 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(panel, UiSy(10), 0);
    auto* title = lv_label_create(panel);
    lv_label_set_text(title, LangString_BOOK_AI_ASK);
    lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
    lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    // R17：整頁問答加範圍標示（選區問答有原文區塊，不需標示）。
    if (!s_has_sel_range) {
        auto* scope_label = lv_label_create(panel);
        lv_label_set_text(scope_label, LangString_BOOK_AI_ASK_PAGE);
        lv_obj_set_style_text_font(scope_label, UiFont(UiFontRole::Emphasis), 0);
        lv_obj_set_style_text_color(scope_label, UiColorForeground(), 0);
        if (s_page_mode) {
            // 頁面圖答案頁標明書名與頁碼（問題頁縮圖不在答案頁重複）。
            char page_text[32];
            std::snprintf(page_text, sizeof(page_text), LangString_BOOK_PAGE_FMT,
                          s_page_ref.page_number);
            auto* book_label = lv_label_create(panel);
            lv_label_set_text(book_label,
                              (s_book_title + "（" + page_text + "）").c_str());
            lv_label_set_long_mode(book_label, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(book_label, lv_pct(100));
            lv_obj_set_style_text_font(book_label, UiFont(), 0);
            lv_obj_set_style_text_color(book_label, UiColorForeground(), 0);
        }
    }
    // R5：答案頁回顯問題（比照語音覆蓋頁「你的問題」單行截斷），
    // 連問兩題分得清哪個答案對哪個問題（翻譯含目標語言）。
    if (!s_last_question.empty()) {
        const lv_font_t* font = UiFont();
        const lv_coord_t content_w = LV_HOR_RES - UiSx(32);
        std::string shown = s_last_question;
        const std::string fixed = std::string(LangString_BOOK_AI_YOUR_QUESTION) + "「」";
        if (ScreenMeasureTextWidth(font, (fixed + shown).c_str()) > content_w) {
            shown = ScreenEllipsizeText(shown, font,
                                        content_w - ScreenMeasureTextWidth(font, fixed.c_str()));
        }
        auto* question_label = lv_label_create(panel);
        lv_label_set_text(question_label,
                          (std::string(LangString_BOOK_AI_YOUR_QUESTION) + "「" + shown + "」").c_str());
        lv_label_set_long_mode(question_label, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(question_label, lv_pct(100));
        lv_obj_set_style_text_font(question_label, font, 0);
        lv_obj_set_style_text_color(question_label, UiColorForeground(), 0);
    }
    // 第 4 項：選區問答的答案頁亦顯示選取原文（整頁問答不顯示）。
    // S13：限高 12 行降至 4 行——原文不再壓縮答案視口，超長在區塊內捲。
    AddSelectedTextLine(panel, 4);
    auto* scroll = lv_obj_create(panel);
    s_scroll = scroll;
    lv_obj_remove_style_all(scroll);
    lv_obj_set_width(scroll, lv_pct(100));
    lv_obj_set_flex_grow(scroll, 1);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
    auto* label = lv_label_create(scroll);
    s_answer_label = label;
    lv_label_set_text(label, answer.c_str());
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, lv_pct(100));
    lv_obj_set_style_text_font(label, UiFont(), 0);
    lv_obj_set_style_text_color(label, UiColorForeground(), 0);
    lv_obj_set_style_text_line_space(label, UiSy(6), 0);
    // 第 5 項：捲動即更新翻頁鈕狀態（手勢／硬體鍵捲動也走這裡）。
    lv_obj_add_event_cb(scroll, [](lv_event_t*) { UpdateAnswerNavButtons(); }, LV_EVENT_SCROLL, nullptr);
    // 底部兩列（比照語音覆蓋頁）：翻頁列＋動作列。舊版四鈕＋進度
    // 同列，470 上每顆僅約 109px，「存成備註／回問題頁」120px、
    // 「已存成備註」150px 標籤被裁切（Abel 實機回報）；分列後翻頁
    // 鈕約 229px、動作鈕約 311px，標籤完整顯示。單頁隱藏翻頁列，
    // 捲動區擴高、動作列釘底不跳位。
    auto* nav_row = lv_obj_create(panel);
    lv_obj_remove_style_all(nav_row);
    lv_obj_set_width(nav_row, lv_pct(100));
    lv_obj_set_height(nav_row, UiSy(52));
    lv_obj_set_flex_flow(nav_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(nav_row, UiSx(8), 0);
    // 第 5 項：翻頁改有界捲動——lv_obj_scroll_by() 不 clamp，單頁答案點
    // 下一頁會把內容整個移出視口（空頁）；lv_obj_scroll_by_bounded()  clamp
    // 在 scroll_max 內，翻不出空頁。翻完更新按鈕狀態。
    auto* prev = AiButton(nav_row, LangString_BOOK_AI_PREV, [](lv_event_t*) {
        if (s_scroll != nullptr && lv_obj_is_valid(s_scroll)) {
            lv_obj_scroll_by_bounded(s_scroll, 0, lv_obj_get_height(s_scroll) - (UiFont()->line_height + UiSy(6)), LV_ANIM_OFF);  // R16 保留一行重疊
            UpdateAnswerNavButtons();
        }
    });
    auto* next = AiButton(nav_row, LangString_BOOK_AI_NEXT, [](lv_event_t*) {
        if (s_scroll != nullptr && lv_obj_is_valid(s_scroll)) {
            lv_obj_scroll_by_bounded(s_scroll, 0, -(lv_obj_get_height(s_scroll) - (UiFont()->line_height + UiSy(6))), LV_ANIM_OFF);
            UpdateAnswerNavButtons();
        }
    });
    s_prev_btn = prev;
    s_next_btn = next;
    // R16＋S13：進度標籤固定寬，建頁後由 UpdateAnswerNavButtons
    // 填字；單頁整個翻頁列隱藏，進度一併不顯示。
    s_progress_label = BookReadingAiAddProgressLabel(nav_row);
    lv_obj_set_flex_grow(prev, 1);
    lv_obj_set_flex_grow(next, 1);
    auto* action_row = lv_obj_create(panel);
    lv_obj_remove_style_all(action_row);
    lv_obj_set_width(action_row, lv_pct(100));
    lv_obj_set_height(action_row, UiSy(52));
    lv_obj_set_flex_flow(action_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(action_row, UiSx(8), 0);
    // P3：選區問答才有〔存成備註〕（整頁問答沒有固定選取範圍可寫回）。
    lv_obj_t* save_note = nullptr;
    if (s_has_sel_range) {
        const bool already_saved = !s_saved_answer.empty() && s_saved_answer == s_last_answer;
        save_note = AiButton(action_row,
                             already_saved ? LangString_BOOK_AI_NOTE_SAVED : LangString_BOOK_AI_SAVE_NOTE,
                             [](lv_event_t*) { OnSaveAnswerAsNote(); });
        if (already_saved) {
            BookReadingAiSetSavedNoteButtonState(save_note);  // R6：同答案已存，純文字呈現
        }
        s_save_note_btn = save_note;
        lv_obj_set_flex_grow(save_note, 1);
    }
    // 關閉分層：答案頁〔關閉〕回問題頁（選取原文／快捷列／自訂問題
    // 都還在，可馬上再問）；問題頁〔關閉〕才離開面板。返回鍵同分層
    // （BookReadingAiHandleBackKey），兩者行為一致。
    auto* close =
        AiButton(action_row, LangString_BOOK_AI_BACK_QUESTION, [](lv_event_t*) { BackToQuestionPage(); });  // R5
    lv_obj_set_flex_grow(close, 1);
    // 第 5 項：建頁即上漆一次翻頁鈕狀態——單頁答案開頁即隱藏兩顆翻頁鈕。
    // 先強制排版，否則 flex 尚未算出捲動區尺寸、scroll_bottom 讀到 0，
    // 多頁答案也會被誤判為單頁。
    lv_obj_update_layout(panel);
    UpdateAnswerNavButtons();
}

static void OnAskPoll(lv_timer_t*) {
    if (s_pending_request == nullptr || s_panel == nullptr || !lv_obj_is_valid(s_panel)) {
        StopPoll();
        return;
    }
    if (!s_pending_request->completed.load(std::memory_order_acquire)) {
        return;
    }
    const auto request = s_pending_request;
    const bool voice = s_pending_voice;
    StopPoll();
    ApplyAskResult(request, voice);
}

static bool SubmitJob(ReadingAiRequest request, bool voice) {
    if (!request) {
        ShowAskError(LangString_BOOK_AI_BUSY);  // S12：常駐狀態行＋可重送
        return false;
    }
    s_pending_request = std::move(request);
    s_pending_voice = voice;
    s_poll_timer = lv_timer_create(OnAskPoll, 200, nullptr);
    if (s_poll_timer == nullptr) {
        s_pending_request.reset();
        ShowAskError(LangString_BOOK_AI_OFFLINE);
        return false;
    }
    return true;
}

// 翻譯目標語言（Abel 2026-12-11 定案 A＋排除原文語言）：快捷「翻譯」
// 點了彈出選單卡選目標語言，選了以「翻譯成X」送出（現有 text explain
// 端點，伺服器不改）。原文語言由 DetectTextLanguage 依字元主導比例判斷，
// 選單排除對應語言（簡體來源保留繁體中文，簡轉繁有意義）；判斷不確定
// 四個全顯示。選單卡＋透明攔截層掛 read_scr、快捷列下方，不被鍵盤
// 蓋住；收起三條路（取消鈕／返回鍵／點選單外）都只關選單回問題頁，
// 不送出、不關面板。
struct TranslateLangOption {
    TextLanguage source;  // 原文為此語言時排除
    const char* label;
};
static const TranslateLangOption* TranslateLangOptions() {
    static const TranslateLangOption kOptions[] = {
        {TextLanguage::kEnglish, LangString_BOOK_AI_LANG_EN},
        {TextLanguage::kChineseTraditional, LangString_BOOK_AI_LANG_ZH_TW},
        {TextLanguage::kJapanese, LangString_BOOK_AI_LANG_JA},
        {TextLanguage::kKorean, LangString_BOOK_AI_LANG_KO},
    };
    return kOptions;
}
constexpr int kTranslateLangCount = 4;

static void CloseTranslateLangCard() {
    if (s_lang_card != nullptr && lv_obj_is_valid(s_lang_card)) {
        lv_obj_delete(s_lang_card);
    }
    if (s_lang_catcher != nullptr && lv_obj_is_valid(s_lang_catcher)) {
        lv_obj_delete(s_lang_catcher);
    }
    s_lang_card = s_lang_catcher = nullptr;
}

bool BookReadingAiTranslateMenuOpen() {
    return s_lang_card != nullptr && lv_obj_is_valid(s_lang_card);
}

bool BookReadingAiOnAnswerPage() {
    return s_on_answer_page && s_panel != nullptr && lv_obj_is_valid(s_panel);
}

bool BookReadingAiHandleBackKey() {
    if (s_voice_handoff_pending) {
        return true;  // 交接中吃掉返回鍵，保留傳輸中面板等對話介面
    }
    // 關閉分層（與〔關閉〕鈕一致）：翻譯選單開著先關選單；答案頁
    // 先回問題頁；問題頁才由呼叫端關面板離開（一般入口回閱讀畫面，
    // 備註編輯器入口回編輯器）。S6：確認框在更上層，由 UiModal／
    // book_vk 層級判定先取消，不會走到這裡。
    if (s_lang_card != nullptr && lv_obj_is_valid(s_lang_card)) {
        CloseTranslateLangCard();
        return true;
    }
    s_lang_card = nullptr;
    if (s_on_answer_page && s_panel != nullptr && lv_obj_is_valid(s_panel)) {
        BackToQuestionPage();
        return true;
    }
    return false;
}

static void ShowTranslateLangCard(bool show_all = false) {
    if (s_busy) {
        ScreenShowToast(LangString_BOOK_AI_ASKING_WAIT);
        return;
    }
    auto& st = Book_State();
    if (s_panel == nullptr || !lv_obj_is_valid(s_panel) || s_lang_card != nullptr ||
        st.reader.read_scr == nullptr || !lv_obj_is_valid(st.reader.read_scr)) {
        return;
    }
    const TextLanguage source = show_all ? TextLanguage::kUnknown : DetectTextLanguage(s_scope_text);
    const TranslateLangOption* options = TranslateLangOptions();
    // 攔截層＋卡片掛 read_scr（面板與鍵盤層之後建，浮在兩者之上）：
    // 點選單外任何位置（輸入框、動作列、鍵盤區）都先落在透明攔截層，
    // 只收起選單、不送出、不關面板（Abel 2026-12-11 實機回報：選單
    // 無法收起）。卡片在攔截層之後建，卡內按鈕照常可按。
    auto* catcher = lv_obj_create(st.reader.read_scr);
    s_lang_catcher = catcher;
    lv_obj_remove_style_all(catcher);
    lv_obj_set_size(catcher, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(catcher, 0, 0);
    lv_obj_set_style_bg_opa(catcher, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(catcher, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(catcher, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(catcher, [](lv_event_t*) { CloseTranslateLangCard(); }, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(
        catcher,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_lang_catcher) {
                s_lang_catcher = nullptr;
            }
        },
        LV_EVENT_DELETE, nullptr);
    auto* card = lv_obj_create(st.reader.read_scr);
    s_lang_card = card;
    lv_obj_remove_style_all(card);
    lv_obj_add_flag(card, LV_OBJ_FLAG_FLOATING);  // 不進任何 flex，絕對定位
    lv_obj_set_width(card, LV_HOR_RES - UiSx(32));
    lv_obj_set_style_bg_color(card, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, UiColorForeground(), 0);
    lv_obj_set_style_radius(card, UiSx(8), 0);
    lv_obj_set_style_pad_all(card, UiSx(12), 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, UiSy(8), 0);
    lv_obj_clear_flag(card, static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_ELASTIC |
                                                       LV_OBJ_FLAG_SCROLL_MOMENTUM));
    lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(
        card,
        [](lv_event_t* event) {
            if (lv_event_get_target(event) == s_lang_card) {
                s_lang_card = nullptr;
            }
        },
        LV_EVENT_DELETE, nullptr);
    // R13：選單標題「翻譯成」，不再直接跳語言按鈕。
    auto* card_title = lv_label_create(card);
    lv_label_set_text(card_title, LangString_BOOK_AI_TRANSLATE_TO);
    lv_obj_set_style_text_font(card_title, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_style_text_color(card_title, UiColorForeground(), 0);
    // 兩欄排列：排除原文後剩三個也正常（第二列一顆＋取消列）。
    lv_obj_t* row = nullptr;
    int in_row = 0;
    int rows_created = 0;
    for (int i = 0; i < kTranslateLangCount; ++i) {
        if (options[i].source == source) {
            continue;  // 排除原文語言
        }
        if (row == nullptr || in_row == 2) {
            row = lv_obj_create(card);
            ++rows_created;
            lv_obj_remove_style_all(row);
            lv_obj_set_width(row, lv_pct(100));
            lv_obj_set_height(row, UiSy(52));
            lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
            lv_obj_set_style_pad_column(row, UiSx(8), 0);
            in_row = 0;
        }
        const std::string button_text =
            std::string(options[i].label) + (i == s_last_translate_lang ? LangString_BOOK_AI_LAST_SUFFIX : "");
        auto* button = AiButton(
            row, button_text.c_str(),
            [](lv_event_t* event) {
                const int index = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(event)));
                s_last_translate_lang = index;  // 記住上次選的（僅記憶體）
                const std::string question =
                    std::string(LangString_BOOK_AI_TRANSLATE_TO) + TranslateLangOptions()[index].label;
                CloseTranslateLangCard();
                SubmitTextAsk(question);
            },
            reinterpret_cast<void*>(static_cast<intptr_t>(i)));
        lv_obj_set_flex_grow(button, 1);
        if (i == s_last_translate_lang) {
            // R13：上次選的語言以「（上次）」文字標記＋強調字重（墨水屏可辨識）。
            auto* label = lv_obj_get_child(button, 0);
            if (label != nullptr) {
                lv_obj_set_style_text_font(label, UiFont(UiFontRole::Emphasis), 0);
            }
        }
        ++in_row;
    }
    // R13：原文語言判斷錯誤時的逃生口——排除生效時保留「顯示全部語言」。
    const bool has_show_all = !show_all && source != TextLanguage::kUnknown;
    if (has_show_all) {
        auto* show_all_btn = AiButton(card, LangString_BOOK_AI_SHOW_ALL, [](lv_event_t*) {
            CloseTranslateLangCard();
            ShowTranslateLangCard(true);
        });
        lv_obj_set_width(show_all_btn, lv_pct(100));
    }
    auto* cancel = AiButton(card, LangString_BOOK_SEL_CANCEL, [](lv_event_t*) { CloseTranslateLangCard(); });
    lv_obj_set_width(cancel, lv_pct(100));
    // 卡片高度必須明定：lv_obj 預設高 LV_DPI_DEF（130px），不設高時
    // flex 子列溢出被裁切，第二列與取消鈕看不到（89.39 實機回報）。
    // 高＝上下 pad（UiSx(12)×2）＋每列 UiSy(52)（語言列＋取消列）
    // ＋列間距 UiSy(8)×列數。3 或 4 選項皆兩列語言＋一列取消，
    // 470 上約 34＋237＋24＝295px；最壞情況（原文 4 行）卡片底約
    // y=654，仍在鍵盤頂（y=700）上方，不被鍵盤蓋住。
    {
        const int button_rows = rows_created + (has_show_all ? 1 : 0) + 1;  // 語言列＋顯示全部＋取消
        const int children = 1 + button_rows;                               // ＋標題列
        lv_obj_set_height(card, UiSx(12) * 2 + UiFont()->line_height + UiSy(52) * button_rows +
                                    UiSy(8) * (children - 1));
    }
    // 定位在快捷列正下方（read_scr 絕對座標，x 對齊面板 content 左緣
    // UiSx(16)、與輸入框同寬，完整覆蓋輸入框不露 placeholder）。
    // 舊版卡片掛面板下又餵絕對座標，被面板 padding 往下右推錯位
    // （同上回報）；改掛 read_scr 後座標系一致。
    lv_obj_update_layout(s_panel);
    lv_coord_t top = UiSy(200);
    if (s_quick_row != nullptr && lv_obj_is_valid(s_quick_row)) {
        lv_area_t area;
        lv_obj_get_coords(s_quick_row, &area);
        top = area.y2 + UiSy(8);
    }
    // R13：加標題＋顯示全部後卡片變高，底緣不可被鍵盤蓋住：
    // 超出就整卡上移貼齊鍵盤上方（模態選單覆蓋快捷列可接受）。
    // S13：鍵盤高改用實際首選高（注音 tall 16/40＋留白，470 上約
    // 516px），不再寫死估算值。
    const lv_coord_t keyboard_top = LV_VER_RES - ScreenPinyinInputPreferredHeight();
    const lv_coord_t card_h = lv_obj_get_height(card);
    if (top + card_h > keyboard_top - UiSy(8)) {
        top = std::max<lv_coord_t>(UiSy(8), keyboard_top - UiSy(8) - card_h);
    }
    lv_obj_set_pos(card, UiSx(16), top);
}

static void SubmitTextAsk(const std::string& question) {
    if (s_busy) {
        ScreenShowToast(LangString_BOOK_AI_ASKING_WAIT);  // R4：重按有回應，不無聲忽略
        return;
    }
    if (!s_page_mode && s_scope_text.empty()) {
        return;
    }
    s_last_question = question;  // R5：答案頁回顯用
    s_retry.RecordSubmit(false, question);  // S12：失敗後原樣重送（含翻譯語言）
    if (!ReadingAiConfigured()) {
        ShowAskError(LangString_BOOK_AI_NOT_CONFIGURED);
        return;
    }
    // 頁面圖模式：當前頁圖片直送 vision 端點（背景讀條目＋上傳，
    // 逾時 60 秒）；文字模式照舊走 text explain。
    auto request = s_page_mode ? ReadingAiPageAskSubmit(question, s_page_ref, s_book_title, s_person_id)
                               : ReadingAiAskSubmit(question, s_scope_text, s_book_title, s_person_id);
    if (!SubmitJob(std::move(request), false)) {
        return;
    }
    if (!s_page_mode && s_scope_text.size() > 8000) {
        ScreenShowToast(LangString_BOOK_AI_TEXT_TRUNCATED);  // R18：截斷要告知
    }
    SetBusy(true, LangString_BOOK_AI_ASKING);
}

static void SubmitVoiceAsk() {
    if (s_page_mode) {
        return;  // 頁面圖模式第一版不做語音問（按鈕已隱藏，此為縱深防禦）
    }
    if (s_busy) {
        ScreenShowToast(LangString_BOOK_AI_ASKING_WAIT);
        return;
    }
    if (s_scope_text.empty()) {
        return;
    }
    s_retry.RecordSubmit(true, "");  // S12：語音問失敗後重送走同一路徑
    if (!ReadingAiConfigured()) {
        ShowAskError(LangString_BOOK_AI_NOT_CONFIGURED);
        return;
    }
    auto request = ReadingAiContextSubmit(s_scope_text, s_book_title, s_person_id);
    if (!SubmitJob(std::move(request), true)) {
        return;
    }
    if (s_scope_text.size() > 8000) {
        ScreenShowToast(LangString_BOOK_AI_TEXT_TRUNCATED);
    }
    SetBusy(true, LangString_BOOK_AI_SENDING);
}

static void OnCustomQuestion() {
    if (s_busy) {
        ScreenShowToast(LangString_BOOK_AI_ASKING_WAIT);  // S12：忙碌點按有回應
        return;
    }
    if (s_textarea == nullptr || !lv_obj_is_valid(s_textarea)) {
        return;
    }
    const char* text = lv_textarea_get_text(s_textarea);
    if (text == nullptr || text[0] == '\0') {
        ScreenShowToast(LangString_BOOK_AI_EMPTY_QUESTION);
        return;
    }
    SubmitTextAsk(text);
}

void BookReadingAiOpen() {
    auto& st = Book_State();
    ClearStalePanel();
    if (!BookReadingAiCanOpenOrToast()) {
        return;  // S4：與選取入口同一可用性檢查（忙碌／未設定皆有 Toast）
    }
    if (st.reader.session == nullptr || !st.reader.session->IsOpen() || st.reader.read_scr == nullptr ||
        !lv_obj_is_valid(st.reader.read_scr)) {
        return;
    }
    auto& session = *st.reader.session;
    const Page* page = session.CurrentPageData();
    if (page == nullptr) {
        ScreenShowToast(session.IsPageImagesMode() ? LangString_BOOK_PAGE_LOAD_FAILED
                                                   : LangString_BOOK_AI_NO_TEXT);
        return;
    }
    // 頁面圖模式（CBZ／整頁圖 EPUB）：無文字層，改整頁圖問答——
    // 記下當前頁圖片條目參照，送出時背景讀原始條目直送 vision。
    const bool page_mode = session.IsPageImagesMode();
    ReadingAiPageRef page_ref;
    RasterImage page_thumb;
    std::string page_text;
    if (page_mode) {
        const PageItem* image_item = nullptr;
        for (const auto& item : page->items) {
            if (item.kind == ContentKind::kImage && !item.image_href.empty()) {
                image_item = &item;
                break;
            }
        }
        if (image_item == nullptr) {
            ScreenShowToast(LangString_BOOK_AI_PAGE_FORMAT_UNSUPPORTED);
            return;
        }
        page_ref.book_path = session.Info().path;
        page_ref.format = static_cast<int>(session.Info().format);
        page_ref.href = image_item->image_href;
        page_ref.page_number =
            BookComputeFooterPages(true, session.ChapterIndex(), session.ChapterCount(),
                                   session.CurrentPage(), session.PageCount())
                .current;
        // 問題頁縮圖：L8 快取幀（當前頁已解碼顯示）縮小複製；
        // 快取未命中就不顯示縮圖，不為縮圖再解碼一次。
        RasterImage cached;
        // 快取鍵以 item 尺寸為準；預取以 viewport 尺寸入快取，兩者
        // 正常相同，磁碟快取還原等路徑尺寸不同時以 viewport 再查一次。
        const bool cache_hit =
            session.TryCopyCachedPageImage(image_item->image_href, image_item->image_w,
                                           image_item->image_h, cached) ||
            session.TryCopyCachedPageImage(image_item->image_href, session.ViewportWidth(),
                                           session.ViewportHeight(), cached);
        if (cache_hit && !cached.empty()) {
            // 先縮到版面可容納的上限（直向頁約 187×333）；實際掛載時
            // 再依 thumb_slot 量到的寬高 fit 一次，槽位比預估矮也不裁切
            // （舊版只縮到 UiSy(165)=250px 高就置中掛載，flex 槽位實際
            // 僅約 140px，上下被裁、只剩中段一小條）。
            ScaleRasterToFit(cached, UiSx(360), UiSy(220), page_thumb);
        }
        if (page_thumb.empty()) {
            // 快取 miss（當前頁仍載入中／快取被回收或淘汰／入快取時
            // 預取不允許）：問題頁先開、佔位顯示，背景補解碼後補上，
            // 不再整輪缺席（Abel 2026-12-14 實機：縮圖不一定出現）。
            ESP_LOGI(TAG, "page thumb cache miss, async decode");
        }
    } else {
        // 第 6 項 B：選單入口直接問整頁（「問這段」已移除，問整段改靠
        // 長按選取擴到整段）。
        for (const auto& item : page->items) {
            if (item.kind != ContentKind::kText || item.text.empty()) {
                continue;
            }
            if (!page_text.empty()) {
                page_text += "\n";
            }
            page_text += item.text;
        }
        if (page_text.empty()) {
            ScreenShowToast(LangString_BOOK_AI_NO_TEXT);
            return;
        }
    }
    HideReadChrome();
    s_busy = false;
    // S11：已存狀態不跨工作階段殘留——面板若被外部刪樹未走 ClosePanel，
    // 上一輪的 s_saved_answer 會讓同文案答案在新選取上直接顯示已存禁用。
    // 只在外部 Open 入口清，不在 OpenPanel 清：答案頁回問題頁也走
    // OpenPanel，同一工作階段內已存禁用（R6）必須保留。
    s_saved_answer.clear();
    s_retry.Clear();  // S12：新一輪問答，上一題重送狀態不殘留
    s_last_error = nullptr;
    s_custom_question.clear();  // 新一輪問答，自訂問題不帶上一輪殘留
    // 第 4 項：整頁問答沒有選取——明確清掉上一輪殘留，否則面板若經外部
    // 刪樹、下一輪整頁問可能誤帶殘留選取而誤顯示原文行。
    s_has_sel_range = false;
    s_sel_range = BookSourceRange{};
    ResetPageMode();
    s_page_mode = page_mode;
    s_page_ref = std::move(page_ref);
    s_page_thumb = std::move(page_thumb);
    s_scope_text = page_text;
    s_book_title = session.Title().empty() ? session.Info().title : session.Title();
    s_person_id = PersonStore::GetInstance().CurrentPersonId();
    OpenPanel();
}

/** @brief P2：以選區文字為範圍開問答頁（範圍固定） */
void BookReadingAiOpenWithSelection(const std::string& text, const BookSourceRange& range) {
    auto& st = Book_State();
    ClearStalePanel();
    if (!BookReadingAiCanOpenOrToast()) {
        return;  // S4：與選取入口同一可用性檢查（忙碌／未設定皆有 Toast）
    }
    if (text.empty() || st.reader.session == nullptr || !st.reader.session->IsOpen() ||
        st.reader.read_scr == nullptr || !lv_obj_is_valid(st.reader.read_scr)) {
        return;
    }
    HideReadChrome();
    s_busy = false;
    // S11：已存狀態不跨工作階段殘留——面板若被外部刪樹未走 ClosePanel，
    // 上一輪的 s_saved_answer 會讓同文案答案在新選取上直接顯示已存禁用。
    // 只在外部 Open 入口清，不在 OpenPanel 清：答案頁回問題頁也走
    // OpenPanel，同一工作階段內已存禁用（R6）必須保留。
    s_saved_answer.clear();
    s_retry.Clear();  // S12：新一輪問答，上一題重送狀態不殘留
    s_last_error = nullptr;
    s_custom_question.clear();  // 新一輪問答，自訂問題不帶上一輪殘留
    ResetPageMode();  // 選區問答為文字模式，不帶頁面圖殘留
    s_scope_text = text;
    s_book_title = st.reader.session->Info().title;
    s_person_id = PersonStore::GetInstance().CurrentPersonId();
    // P3：記住選取範圍，答案頁〔存成備註〕寫回同一段選取。
    s_sel_range = range;
    s_has_sel_range = SourceBefore(range.start, range.end);
    OpenPanel();
}


/** @brief 把 s_page_thumb fit 進目前問題頁槽位（完整顯示、不裁切、置中）。 */
static bool AttachThumbToCurrentSlot() {
    if (s_thumb_slot == nullptr || !lv_obj_is_valid(s_thumb_slot) || s_page_thumb.empty() ||
        s_panel == nullptr || !lv_obj_is_valid(s_panel)) {
        return false;
    }
    lv_obj_update_layout(s_panel);
    const lv_coord_t slot_w = lv_obj_get_content_width(s_thumb_slot);
    const lv_coord_t slot_h = lv_obj_get_content_height(s_thumb_slot);
    RasterImage fitted;
    if (slot_w <= 0 || slot_h <= 0 ||
        !ScaleRasterToFit(s_page_thumb, slot_w, slot_h, fitted) || fitted.empty()) {
        ESP_LOGW(TAG, "page thumb attach deferred slot=%dx%d", slot_w, slot_h);
        return false;
    }
    ESP_LOGI(TAG, "page thumb slot=%dx%d image=%dx%d", slot_w, slot_h, fitted.width,
             fitted.height);
    // 每次建面板複製一份交給 slot（DELETE 時釋放），靜態縮圖保留供
    // 答案頁回問題頁重建。Attach 會清掉佔位標籤。
    AttachPageImageToSlot(s_thumb_slot, new RasterImage(std::move(fitted)), EpdContentRole::Illustration);
    return true;
}

static void ShowThumbPlaceholder(const char* text) {
    if (s_thumb_slot == nullptr || !lv_obj_is_valid(s_thumb_slot)) {
        return;
    }
    lv_obj_clean(s_thumb_slot);
    auto* placeholder = lv_label_create(s_thumb_slot);
    lv_label_set_text(placeholder, text);
    lv_obj_set_style_text_font(placeholder, UiFont(), 0);
    lv_obj_set_style_text_color(placeholder, UiColorForeground(), 0);
    lv_obj_clear_flag(placeholder, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(placeholder);
}

struct PageThumbWork {
    uint32_t generation = 0;
    ReadingAiPageRef ref;
    int max_w = 0;
    int max_h = 0;
};

struct PageThumbDone : ScreenUiCompletion {
    uint32_t generation = 0;
    std::string key;
    RasterImage image;
    bool ok = false;
};

static void PageThumbWorker(void* arg) {
    {
        PowerCpuWorkHold cpu_work;
        std::unique_ptr<PageThumbWork> work(static_cast<PageThumbWork*>(arg));
        auto done = std::make_unique<PageThumbDone>();
        done->generation = work->generation;
        done->key = PageThumbKey(work->ref);
        // 自開文件解碼小圖（與送圖路徑同款），不搶頁面圖預取的文件；
        // 當前頁顯示不依賴此結果，慢也不擋提問。
        try {
            done->ok = LoadPageThumbnailL8(work->ref.book_path,
                                           static_cast<BookFormat>(work->ref.format),
                                           work->ref.href, work->max_w, work->max_h,
                                           done->image) &&
                       !done->image.empty();
        } catch (const std::bad_alloc&) {
            done->ok = false;
            done->image.Reset();
        }
        done->apply = [](ScreenUiCompletion* completion) {
            std::unique_ptr<PageThumbDone> msg(static_cast<PageThumbDone*>(completion));
            if (msg->generation != s_thumb_generation || !s_page_mode ||
                msg->key != PageThumbKey(s_page_ref)) {
                return;  // 面板已關／換頁：舊結果作廢
            }
            s_thumb_pending = false;
            if (msg->ok) {
                s_page_thumb = std::move(msg->image);
                if (!s_on_answer_page) {
                    AttachThumbToCurrentSlot();
                }
            } else {
                s_thumb_failed_key = msg->key;
                if (!s_on_answer_page) {
                    ShowThumbPlaceholder(LangString_BOOK_PAGE_LOAD_FAILED);
                }
            }
        };
        ScreenCompleteWork(done.release());
    }
    vTaskDeleteWithCaps(nullptr);
}

/** @brief 縮圖快取 miss 時背景補解碼（同代次只跑一支，失敗本輪不重試）。 */
static void StartPageThumbLoad() {
    if (!s_page_mode || !s_page_thumb.empty() || s_thumb_pending ||
        s_thumb_failed_key == PageThumbKey(s_page_ref)) {
        return;
    }
    auto work = std::make_unique<PageThumbWork>();
    work->generation = s_thumb_generation;
    work->ref = s_page_ref;
    work->max_w = UiSx(360);
    work->max_h = UiSy(220);
    s_thumb_pending = true;
    const BaseType_t created =
        FirmwareCreateTask(PageThumbWorker, "book_thumb", 16 * 1024, work.get(),
                           tskIDLE_PRIORITY + 1, nullptr, 0,
                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (created != pdPASS) {
        ESP_LOGW(TAG, "page thumb worker create failed");
        s_thumb_pending = false;
        s_thumb_failed_key = PageThumbKey(s_page_ref);
        ShowThumbPlaceholder(LangString_BOOK_PAGE_LOAD_FAILED);
        return;
    }
    work.release();
}

static void OpenPanel() {

    s_on_answer_page = false;  // 問題頁（入口新開或答案頁關閉分層回來皆同）
    auto& st = Book_State();
    auto* panel = lv_obj_create(st.reader.read_scr);
    s_panel = panel;
    AttachPanelDeleteGuard();
    lv_obj_remove_style_all(panel);
    // S13 版面釘底：面板高度只到鍵盤頂（實際首選高，注音 tall 約
    // 516px），摘錄區 flex 吃剩餘高度，快捷列／輸入框／動作列釘在
    // 鍵盤正上方，不再隨摘錄行數漂移。候選列展開時鍵盤向上長高
    // 覆蓋動作列（既有行為，打字選字期間）。
    lv_obj_set_size(panel, LV_HOR_RES, LV_VER_RES - ScreenPinyinInputPreferredHeight());
    lv_obj_set_pos(panel, 0, 0);
    lv_obj_set_style_bg_color(panel, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(panel, UiFont(), 0);  // 阻斷 read_scr 閱讀字型繼承
    lv_obj_set_style_pad_all(panel, UiSx(16), 0);
    lv_obj_set_style_pad_bottom(panel, UiSy(8), 0);  // 動作列貼齊鍵盤頂
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);
    // 頁面圖模式列距收緊，把高度讓給縮圖槽位。
    lv_obj_set_style_pad_row(panel, s_page_mode ? UiSy(6) : UiSy(10), 0);
    // 頁面圖模式不另建標題行（「問這頁 · 書名（第 N 頁）」已標明），
    // 高度讓給縮圖；文字模式維持原標題。
    if (!s_page_mode) {
        auto* title = lv_label_create(panel);
        lv_label_set_text(title, LangString_BOOK_AI_ASK);
        lv_obj_set_style_text_font(title, UiFont(UiFontRole::TitleEmphasis), 0);
        lv_obj_set_style_text_color(title, UiColorForeground(), 0);
    }
    // 第 4 項：選區問答的問題頁顯示選取原文（標題下方、快捷問句列上方；
    // 整頁問答 s_has_sel_range 為 false，不顯示）。S13：摘錄 flex 吃
    // 剩餘高度（超長區塊內捲），整頁問答以 spacer 佔同位置釘底。
    lv_obj_t* thumb_slot = nullptr;  // 頁面圖縮圖槽位（版面定版後才掛圖，見下方）
    if (!s_has_sel_range) {
        if (s_page_mode) {
            // 頁面圖模式摘錄區改頁面縮圖＋書名＋第 N 頁：確認問的是
            // 這一頁。範圍標示與書名合併一行（舊版三行標題吃掉縮圖
            // 高度）；縮圖吃 flex 剩餘高度，掛載時依槽位實際尺寸 fit。
            char page_text[32];
            std::snprintf(page_text, sizeof(page_text), LangString_BOOK_PAGE_FMT,
                          s_page_ref.page_number);
            auto* book_label = lv_label_create(panel);
            lv_label_set_text(book_label,
                              (std::string(LangString_BOOK_AI_ASK_PAGE) + " · " + s_book_title +
                               "（" + page_text + "）")
                                  .c_str());
            lv_label_set_long_mode(book_label, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(book_label, lv_pct(100));
            lv_obj_set_style_text_font(book_label, UiFont(UiFontRole::Emphasis), 0);
            lv_obj_set_style_text_color(book_label, UiColorForeground(), 0);
            thumb_slot = lv_obj_create(panel);
            lv_obj_remove_style_all(thumb_slot);
            lv_obj_set_width(thumb_slot, lv_pct(100));
            lv_obj_set_height(thumb_slot, 0);
            lv_obj_set_flex_grow(thumb_slot, 1);
            lv_obj_clear_flag(thumb_slot, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_clear_flag(thumb_slot, LV_OBJ_FLAG_SCROLLABLE);
            s_thumb_slot = thumb_slot;
            if (s_page_thumb.empty()) {
                // 佔位狀態而非空白：載入中／本輪解碼失敗分開顯示。
                auto* placeholder = lv_label_create(thumb_slot);
                lv_label_set_text(placeholder,
                                  s_thumb_failed_key == PageThumbKey(s_page_ref)
                                      ? LangString_BOOK_PAGE_LOAD_FAILED
                                      : LangString_BOOK_LOADING);
                lv_obj_set_style_text_font(placeholder, UiFont(), 0);
                lv_obj_set_style_text_color(placeholder, UiColorForeground(), 0);
                lv_obj_clear_flag(placeholder, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_center(placeholder);
            }
        } else {
            auto* scope_label = lv_label_create(panel);  // R17：整頁問答範圍標示
            lv_label_set_text(scope_label, LangString_BOOK_AI_ASK_PAGE);
            lv_obj_set_style_text_font(scope_label, UiFont(UiFontRole::Emphasis), 0);
            lv_obj_set_style_text_color(scope_label, UiColorForeground(), 0);
            auto* spacer = lv_obj_create(panel);
            lv_obj_remove_style_all(spacer);
            lv_obj_set_width(spacer, lv_pct(100));
            lv_obj_set_height(spacer, 0);
            lv_obj_set_flex_grow(spacer, 1);
            lv_obj_clear_flag(spacer, LV_OBJ_FLAG_SCROLLABLE);
        }
    }
    AddSelectedTextLine(panel, 4, true);

    // R4：狀態行移到快捷列上方並加大字重——載入回饋不再是鍵盤頂一行小字。
    // S12：狀態列右側〔重送上一題〕，失敗才顯示；錯誤文案常駐狀態行。
    auto* status_row = lv_obj_create(panel);
    lv_obj_remove_style_all(status_row);
    lv_obj_set_width(status_row, lv_pct(100));
    // 頁面圖模式狀態列收矮（單行文案），高度讓給縮圖槽位。
    lv_obj_set_height(status_row, s_page_mode ? UiSy(34) : UiSy(48));
    lv_obj_set_flex_flow(status_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(status_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(status_row, UiSx(8), 0);
    auto* status = lv_label_create(status_row);
    s_status = status;
    lv_label_set_text(status, "");
    lv_label_set_long_mode(status, LV_LABEL_LONG_WRAP);
    lv_obj_set_flex_grow(status, 1);
    lv_obj_set_style_text_font(status, UiFont(UiFontRole::Emphasis), 0);
    lv_obj_set_style_text_color(status, UiColorForeground(), 0);
    auto* resend = AiButton(status_row, LangString_BOOK_AI_RESEND, [](lv_event_t*) {
        if (s_busy) {
            ScreenShowToast(LangString_BOOK_AI_ASKING_WAIT);
            return;
        }
        if (!s_retry.CanResend(s_busy)) {
            return;
        }
        // 原樣重送：翻譯含目標語言、快捷／自訂問題照舊，語音走上下文。
        if (s_retry.voice) {
            SubmitVoiceAsk();
        } else {
            SubmitTextAsk(s_retry.question);
        }
    });
    s_resend_btn = resend;
    lv_obj_set_height(resend, s_page_mode ? UiSy(34) : UiSy(48));
    // 寬度依文案量測（英文較長），下限 UiSx(150) 保持好按。
    lv_obj_set_width(resend, std::max<lv_coord_t>(
                                 UiSx(150), ScreenMeasureTextWidth(UiFont(), LangString_BOOK_AI_RESEND) +
                                                UiSx(24)));
    lv_obj_add_flag(resend, LV_OBJ_FLAG_HIDDEN);
    if (s_retry.failed && s_last_error != nullptr) {
        // 面板重建（如答案頁回問題頁）時錯誤與重送入口不消失。
        lv_label_set_text(status, s_last_error);
        lv_obj_clear_flag(resend, LV_OBJ_FLAG_HIDDEN);
    }

    auto* quick_row = lv_obj_create(panel);
    s_quick_row = quick_row;
    lv_obj_remove_style_all(quick_row);
    lv_obj_set_width(quick_row, lv_pct(100));
    lv_obj_set_height(quick_row, s_page_mode ? UiSy(44) : UiSy(52));
    lv_obj_set_flex_flow(quick_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(quick_row, UiSx(8), 0);
    // 快捷列：解釋／翻譯／摘要，文字與頁面圖模式標籤一致（Abel 定案 A；
    // 問題頁已標明「問這頁」，按鈕不再重複「這頁」）。文字模式翻譯點了
    // 選目標語言；頁面圖模式直接送出，送出的問題仍帶「這頁」脈絡
    // （user_data 為完整問法，與標籤分開）。
    const auto submit_label = [](lv_event_t* event) {
        if (auto* question = static_cast<const char*>(lv_event_get_user_data(event))) {
            SubmitTextAsk(question);
            return;
        }
        auto* label = lv_obj_get_child(static_cast<lv_obj_t*>(lv_event_get_target(event)), 0);
        if (label != nullptr) {
            SubmitTextAsk(lv_label_get_text(label));
        }
    };
    auto* explain = AiButton(quick_row, LangString_BOOK_AI_EXPLAIN, submit_label,
                             s_page_mode ? const_cast<char*>(LangString_BOOK_AI_PAGE_EXPLAIN)
                                         : nullptr);
    auto* translate =
        s_page_mode ? AiButton(quick_row, LangString_BOOK_AI_TRANSLATE, submit_label,
                               const_cast<char*>(LangString_BOOK_AI_PAGE_TRANSLATE))
                    : AiButton(quick_row, LangString_BOOK_AI_TRANSLATE,
                               [](lv_event_t*) { ShowTranslateLangCard(); });
    auto* summary = AiButton(quick_row, LangString_BOOK_AI_SUMMARY, submit_label,
                             s_page_mode ? const_cast<char*>(LangString_BOOK_AI_PAGE_SUMMARY)
                                         : nullptr);
    lv_obj_set_flex_grow(explain, 1);
    lv_obj_set_flex_grow(translate, 1);
    lv_obj_set_flex_grow(summary, 1);
    if (s_page_mode) {  // 按鈕高同步列高，否則溢出列外
        lv_obj_set_height(explain, UiSy(44));
        lv_obj_set_height(translate, UiSy(44));
        lv_obj_set_height(summary, UiSy(44));
    }
    s_busy_btns[0] = explain;
    s_busy_btns[1] = translate;
    s_busy_btns[2] = summary;

    auto* textarea = lv_textarea_create(panel);
    s_textarea = textarea;
    lv_obj_set_width(textarea, lv_pct(100));
    // S13：文字模式讓摘錄區有約 4 行可見高；頁面圖模式收矮讓縮圖放大。
    lv_obj_set_height(textarea, s_page_mode ? UiSy(56) : UiSy(96));
    lv_textarea_set_max_length(textarea, 200);
    lv_textarea_set_placeholder_text(textarea, LangString_BOOK_AI_CUSTOM_QUESTION);
    if (!s_custom_question.empty()) {
        // 答案頁關閉分層回問題頁：還原剛才打的自訂問題，可改字再送。
        lv_textarea_set_text(textarea, s_custom_question.c_str());
    }
    lv_obj_set_style_text_font(textarea, UiFont(), 0);
    lv_obj_set_style_text_color(textarea, UiColorForeground(), 0);
    lv_obj_set_style_bg_color(textarea, UiColorBackground(), 0);
    lv_obj_set_style_bg_opa(textarea, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(textarea, UiColorForeground(), 0);
    lv_obj_set_style_border_width(textarea, 1, 0);
    lv_obj_set_style_radius(textarea, UiSx(8), 0);

    auto* action_row = lv_obj_create(panel);
    lv_obj_remove_style_all(action_row);
    lv_obj_set_width(action_row, lv_pct(100));
    lv_obj_set_height(action_row, s_page_mode ? UiSy(44) : UiSy(52));
    lv_obj_set_flex_flow(action_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(action_row, UiSx(8), 0);
    auto* send = AiButton(action_row, LangString_BOOK_AI_SEND, [](lv_event_t*) { OnCustomQuestion(); });
    // 頁面圖模式第一版不做語音問：不建〔語音問〕鈕，送出／關閉各半。
    lv_obj_t* voice = nullptr;
    if (!s_page_mode) {
        voice = AiButton(action_row, LangString_BOOK_AI_VOICE_ASK, [](lv_event_t*) { SubmitVoiceAsk(); });
    }
    auto* close = AiButton(action_row, LangString_BOOK_AI_CLOSE, [](lv_event_t*) { ClosePanel(); });
    s_close_btn = close;
    lv_obj_set_flex_grow(send, 1);
    if (s_page_mode) {
        lv_obj_set_height(send, UiSy(44));
        lv_obj_set_height(close, UiSy(44));
    }
    if (voice != nullptr) {
        lv_obj_set_flex_grow(voice, 1);
    }
    lv_obj_set_flex_grow(close, 1);
    s_busy_btns[3] = send;
    s_busy_btns[4] = voice;
    if (s_busy) {
        SetBusy(true, LangString_BOOK_AI_ASKING);  // 回問題頁時若仍忙碌保持禁用
    }

    // 頁面縮圖最後掛載：先強制排版量出 flex 槽位實際寬高，再把縮圖
    // fit 進槽位（完整顯示、不裁切、置中）。舊版以預估高度縮圖後直接
    // 置中，槽位比圖矮時上下被裁（Abel 實機：只剩中段一小條）。
    if (thumb_slot != nullptr) {
        if (!AttachThumbToCurrentSlot()) {
            if (!s_page_thumb.empty()) {
                // 縮圖已就緒但槽位尺寸未定：下一輪 UI 再掛一次。
                const uint32_t generation = s_thumb_generation;
                ScreenLvAsync(
                    [](void* user_data) {
                        if (static_cast<uint32_t>(reinterpret_cast<uintptr_t>(user_data)) ==
                                s_thumb_generation &&
                            !s_on_answer_page) {
                            AttachThumbToCurrentSlot();
                        }
                    },
                    reinterpret_cast<void*>(static_cast<uintptr_t>(generation)));
            } else {
                // 縮圖尚未就緒（快取 miss）：背景補解碼，完成後補掛；
                // 不擋問題頁開啟與提問。
                StartPageThumbLoad();
            }
        }
    }

    // 第 7 項：鍵盤改掛無 padding 全屏層（比照書架遮罩），不再掛在
    // pad_all = UiSx(16) 的面板下，否則左右各縮 23px、底部留空 23px。
    auto* keyboard_layer = CreateKeyboardLayer();
    if (keyboard_layer == nullptr) {
        ScreenShowToast(LangString_BOOK_AI_OFFLINE);
        ClosePanel();
        return;
    }
    auto* keyboard = ScreenPinyinInputCreate(keyboard_layer, textarea, OnCustomQuestion);
    if (keyboard == nullptr) {
        ScreenShowToast(LangString_BOOK_AI_OFFLINE);
        ClosePanel();
        return;
    }
    lv_obj_add_state(textarea, LV_STATE_FOCUSED);
}

/**
 * @brief 關閉分層（Abel 2026-12-11 定案 A）：答案頁〔關閉〕／返回鍵
 * 先回問題頁，選取原文、快捷列、自訂問題入口都還在，可馬上再問
 * （解釋完再翻譯不用重新選取）；問題頁〔關閉〕／返回鍵才離開面板
 * （ClosePanel，一般入口回閱讀畫面、備註編輯器入口回編輯器）。
 * 範圍文字／選取範圍／自訂問題內容保留，只丟棄目前答案；面板
 * 刪樹與指標清理比照答案頁建立時的做法，DELETE 自清冪等。
 */
static void BackToQuestionPage() {
    if (s_panel == nullptr || !lv_obj_is_valid(s_panel)) {
        s_panel = nullptr;
        s_on_answer_page = false;
        return;
    }
    lv_obj_delete(s_panel);
    s_panel = s_scroll = s_answer_label = s_textarea = s_status = s_prev_btn = s_next_btn = s_quick_row =
        s_lang_card = s_save_note_btn = s_progress_label = s_resend_btn = s_close_btn = nullptr;
    s_thumb_slot = nullptr;
    for (auto*& btn : s_busy_btns) btn = nullptr;
    s_last_answer.clear();
    OpenPanel();  // 內部標記 s_on_answer_page=false 並還原自訂問題
}
