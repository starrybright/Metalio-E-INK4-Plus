#include <lvgl.h>
#include "business/conversation/conversation_presentation.h"

// assistant_flow.cc — split from assistant_screen.cc
#include <cstring>
#include <mutex>
#include <string>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include "sysmgmt/tasks/task_executor.h"
#include "ui/apps/assistant/assistant_boot_photo.h"
#include "ui/apps/assistant/assistant_screen_priv.h"
#include "ui/apps/assistant/assistant_follow_tail.h"
#include "ui/apps/assistant/assistant_history_core.h"
#include "ui/apps/assistant/assistant_person.h"
#include "ui/apps/assistant/assistant_flow.h"
#include "ui/apps/assistant/assistant_paginate.h"
#include "ui/common/drawing/a2ui/a2ui.h"
#include "ui/common/drawing/a2ui/a2ui_image.h"
#include "business/conversation/assistant_chat_store.h"
#include "ui/apps/assistant/assistant_screen.h"
#include "ui/apps/book/reader/book_voice_bridge.h"
#include "ui/apps/book/reader/book_voice_bridge_snapshot.h"
#include "assets/lang_screen.h"
#include "boards/common/board/board.h"
#include "ui/common/drawing/display.h"
#include "ui/common/runtime/lvgl/ui_dispatch.h"

// 云端以“Spacer(height=0) + 文本”表示续接上一段，height>0 才是新段落。
// 若 items[at] 起为续接内容则并入 out 末项，返回消耗的项数；否则返回 0。
static size_t TryContinueText(FlowList& out, FlowList& items, size_t at) {
    auto is_text = [](const FlowItem& item) {
        return (item.kind == FlowKind::Text || (item.kind == FlowKind::RichText && !item.spans.empty())) && item.wrap;
    };
    if (out.empty() || at + 1 >= items.size() || items[at].kind != FlowKind::Spacer || items[at].spacer_h != 0) {
        return 0;
    }
    FlowItem& prev = out.back();
    FlowItem& next = items[at + 1];
    if (!is_text(prev) || !is_text(next) || prev.variant != next.variant) {
        return 0;
    }
    // 角色前缀始终另起一段。
    const SpirString& head = next.kind == FlowKind::RichText ? next.spans.front().text : next.text;
    for (const char* role : {"用户：", "User:", "AI：", "AI:", "助手："}) {
        if (head.compare(0, std::strlen(role), role) == 0) {
            return 0;
        }
    }
    auto to_rich = [](FlowItem& item) {
        if (item.kind == FlowKind::Text) {
            SpanRun run;
            run.text = std::move(item.text);
            run.bold = item.bold;
            item.text.clear();
            item.bold = false;
            item.spans.push_back(std::move(run));
            item.kind = FlowKind::RichText;
        }
    };
    to_rich(prev);
    to_rich(next);
    for (auto& span : next.spans) {
        if (prev.spans.back().bold == span.bold) {
            prev.spans.back().text += span.text;
        } else {
            prev.spans.push_back(std::move(span));
        }
    }
    return 2;
}

// 追加一条消息的内容：续接的文本并入末项，其余以 MsgGap 与前一条消息分隔。
static size_t AppendMessageItems(FlowList& out, FlowList&& items) {
    size_t i = TryContinueText(out, items, 0);
    if (i == 0 && !out.empty()) {
        FlowItem gap;
        gap.kind = FlowKind::MsgGap;
        out.push_back(std::move(gap));
    }
    const size_t first = i > 0 ? out.size() - 1 : out.size();
    while (i < items.size()) {
        const size_t used = TryContinueText(out, items, i);
        if (used > 0) {
            i += used;
            continue;
        }
        out.push_back(std::move(items[i++]));
    }
    return first;
}

void AdjustPinAfterDrop(size_t drop) {
    if (Assistant_State().layout.pin_flow_idx < 0) {
        return;
    }
    if (static_cast<size_t>(Assistant_State().layout.pin_flow_idx) < drop) {
        Assistant_State().layout.pin_flow_idx = 0;
    } else {
        Assistant_State().layout.pin_flow_idx -= static_cast<int>(drop);
    }
}

// 总页超过 kMaxPages 时从 flow 头丢掉旧内容，保留最近 kMaxPages 页。
bool Assistant_TrimFlowToMaxPages() {
    if (static_cast<int>(Assistant_State().layout.pages.size()) <= kMaxPages) {
        return false;
    }
    const int keep_from_page = static_cast<int>(Assistant_State().layout.pages.size()) - kMaxPages;
    size_t keep_from = Assistant_State().layout.flow.size();
    for (size_t i = 0; i < Assistant_State().layout.flow.size(); ++i) {
        const int fp =
            (i < Assistant_State().layout.flow_first_page.size()) ? Assistant_State().layout.flow_first_page[i] : -1;
        if (fp >= keep_from_page) {
            keep_from = i;
            break;
        }
    }
    if (keep_from == 0 || keep_from >= Assistant_State().layout.flow.size()) {
        return false;
    }
    Assistant_State().layout.flow.erase(Assistant_State().layout.flow.begin(),
                                        Assistant_State().layout.flow.begin() + static_cast<std::ptrdiff_t>(keep_from));
    AdjustPinAfterDrop(keep_from);
    ESP_LOGW(TAG, "flow trimmed for max %d pages (drop %u items, remain %u)", kMaxPages,
             static_cast<unsigned>(keep_from), static_cast<unsigned>(Assistant_State().layout.flow.size()));
    Assistant_RebuildPages();
    return true;
}

uint32_t Assistant_ContentEpoch() {
    return Assistant_State().stream.content_epoch;
}

void Assistant_BumpContentEpoch() {
    ++Assistant_State().stream.content_epoch;
}

void Assistant_ClearSession() {
    // 內容世代遞增：切換/清除前在途的舊人員 ingest（已擷取舊世代）追加時將被丟棄。
    Assistant_BumpContentEpoch();
    // 內容被明確清除時同步丟棄目前人員快照（保存快照流程內部呼叫時由對方抑制）。
    AssistantPerson_OnSessionCleared();
    AssistantPhoto_ClosePreview(true);
    Assistant_ResetYunxinPagination();
    if (Assistant_State().stream.coalesce_timer != nullptr) {
        esp_timer_stop(Assistant_State().stream.coalesce_timer);
    }
    Assistant_State().stream.coalesce_buf.clear();
    Assistant_State().stream.coalesce_pending = false;
    ChatString{}.swap(Assistant_State().stream.yunxin_text);
    Assistant_State().stream.yunxin_formatter = YunxinTextFormatter{};
    Assistant_State().stream.yunxin_dirty = false;
    Assistant_State().stream.yunxin_rendered = false;
    ChatString{}.swap(Assistant_State().stream.rendered_page_json);
    {
        std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
        Assistant_State().layout.flow.clear();
        Assistant_State().layout.pages.clear();
        Assistant_State().layout.flow_first_page.clear();
        Assistant_State().layout.page_flow_begin.clear();
        Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
        Assistant_State().layout.page_index = 0;
        Assistant_State().layout.pin_flow_idx = -1;
        Assistant_State().layout.has_a2ui_content = false;
    }
    ScreenPaintCoalesceReset(&Assistant_State().stream.page_paint);
    // 与 a2ui updateComponents / deleteSurface 一致：Assistant_abort → 毁控件 → 释像素
    a2ui_image_abort_loads();
    if (Assistant_State().chrome.content != nullptr && lv_obj_is_valid(Assistant_State().chrome.content)) {
        lv_obj_clean(Assistant_State().chrome.content);
    }
    // 控件已銷毀：同步重置 A2UI 元件註冊表，避免殘留指向已銷毀控件的節點。
    a2ui_reset_surface();
    a2ui_image_clear();
    a2ui_image_clear_local();
    Assistant_UpdatePageIndicator();
    // 89.36：flow 已清空，〔看全文〕鈕同步隱藏。
    BridgeRefreshFullTextButton();
}

// 89.36 橋接：flow → 快照視圖的轉接器（純演算法見
// book_voice_bridge_snapshot.h；此處是唯一讀 FlowItem 的地方，
// 橋接側只經下方兩個公開函式取用，不碰 assistant_screen_priv.h）。
struct BridgeFlowAccess {
    BridgeFlowItemView operator()(const FlowItem& item) const {
        BridgeFlowItemView view;
        if (item.kind == FlowKind::MsgGap) {
            view.kind = BridgeFlowItemView::Kind::kGap;
        } else if (item.kind == FlowKind::RichText) {
            view.kind = BridgeFlowItemView::Kind::kRichText;
            view.spans.reserve(item.spans.size());
            for (const auto& span : item.spans) {
                view.spans.push_back(BridgeSpanView{span.text.c_str(), span.bold});
            }
        } else {
            view.kind = BridgeFlowItemView::Kind::kOther;
        }
        return view;
    }
};

bool Assistant_SnapshotLatestAnswer(std::string& out) {
    // flow 是 UI 狀態：快照須在 LVGL 執行緒讀，並持 session_mu 防語音
    // 任務在途追加（§6.5）；結果拷貝進呼叫端自有 std::string，不引用 flow。
    std::string answer;
    {
        std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
        answer = BridgeSnapshotLatestAssistantTurn(Assistant_State().layout.flow.begin(),
                                                   Assistant_State().layout.flow.end(),
                                                   LangString_ASSISTANT_AI_PREFIX, BridgeFlowAccess{});
    }
    if (answer.empty()) {
        return false;
    }
    out = std::move(answer);
    return true;
}

bool Assistant_SnapshotLatestQuestion(std::string& out) {
    // 與答案快照同一路徑、同一把鎖：快照在 LVGL 執行緒讀 flow，結果拷貝
    // 進呼叫端自有 std::string，不引用 flow（D5）。
    std::string question;
    {
        std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
        question = BridgeSnapshotLatestUserTurn(Assistant_State().layout.flow.begin(),
                                                Assistant_State().layout.flow.end(),
                                                LangString_ASSISTANT_USER_PREFIX, LangString_ASSISTANT_AI_PREFIX,
                                                BridgeFlowAccess{});
    }
    if (question.empty()) {
        return false;
    }
    out = std::move(question);
    return true;
}

bool Assistant_FlowHasAssistantTurn() {
    std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
    return BridgeHasAssistantTurn(Assistant_State().layout.flow.begin(), Assistant_State().layout.flow.end(),
                                  LangString_ASSISTANT_AI_PREFIX, BridgeFlowAccess{});
}

void PresentAppendUi(bool jump_to_new, int reflow_from_page, bool show_content,
                     bool has_assistant_append = false) {
    bool want_paint = false;
    {
        std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
        want_paint = jump_to_new || Assistant_State().layout.page_index >= reflow_from_page;
        if (want_paint && !jump_to_new) {
            const int64_t now = esp_timer_get_time();
            if (now - Assistant_State().stream.last_stream_paint_us < kStreamPaintMinUs) {
                want_paint = false;
            } else {
                Assistant_State().stream.last_stream_paint_us = now;
            }
        } else if (want_paint) {
            Assistant_State().stream.last_stream_paint_us = esp_timer_get_time();
        }
    }

    Display* display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard lock(display);
    if (!lock) {
        return;
    }
    if (!ConversationPresentation::IsActive() || Assistant_State().chrome.content == nullptr ||
        !lv_obj_is_valid(Assistant_State().chrome.content)) {
        return;
    }
    if (!Assistant_State().layout.a2ui_ready) {
        Assistant_EnsureA2ui(Assistant_State().chrome.scr);
        if (!Assistant_State().layout.a2ui_ready) {
            return;
        }
    }
    a2ui_set_host(Assistant_State().chrome.content);
    if (show_content) {
        Assistant_HideIdleHint();
    }
    if (want_paint) {
        Assistant_RequestRenderCurrentPage();
    } else {
        Assistant_UpdatePageIndicator();
    }
    // 89.36：flow 有已完成的 assistant turn 時顯示〔看全文〕鈕（顯示鎖內，
    // 與 Assistant_UpdatePageIndicator 同款呼叫位置）。
    // S10：assistant 追加先通知橋接（記錄串流時間、覆蓋頁新內容標示、
    // 按鈕改〔看目前內容〕），通知內含按鈕刷新，不重複呼叫。
    if (has_assistant_append) {
        BridgeNotifyAssistantAppend();
    } else {
        BridgeRefreshFullTextButton();
    }
}

void Assistant_AppendFlowAndShow(FlowList&& chunk, bool jump_to_new) {
    if (chunk.empty()) {
        return;
    }
    // S10：本批是否含 assistant 文字（與快照同一認定：RichText 首 span
    // 為粗體 AI 前綴）；歷史回放不是串流，不通知。
    bool has_assistant_append = false;
    if (!Assistant_State().layout.replaying_history) {
        for (const auto& item : chunk) {
            if (item.kind == FlowKind::RichText && !item.spans.empty() && item.spans.front().bold &&
                item.spans.front().text == LangString_ASSISTANT_AI_PREFIX) {
                has_assistant_append = true;
                break;
            }
        }
    }
    int reflow_from_page = 0;
    bool page_advanced = false;
    {
        std::lock_guard<std::mutex> g(Assistant_State().stream.session_mu);
        // 尾端跟隨：重排前記錄使用者是否停在最後一頁，串流跨頁增長時據此自動翻頁。
        const bool following_tail =
            AssistantFollowingTail(Assistant_State().layout.page_index, Assistant_State().layout.pages.size());
        const int page_before = Assistant_State().layout.page_index;
        const size_t chunk_at = AppendMessageItems(Assistant_State().layout.flow, std::move(chunk));
        if (jump_to_new) {
            if (Assistant_State().layout.replaying_history) {
                Assistant_State().layout.pin_flow_idx = static_cast<int>(Assistant_State().layout.flow.size()) - 1;
                while (Assistant_State().layout.pin_flow_idx >= 0 &&
                       Assistant_State().layout.flow[static_cast<size_t>(Assistant_State().layout.pin_flow_idx)].kind ==
                           FlowKind::MsgGap) {
                    --Assistant_State().layout.pin_flow_idx;
                }
            } else {
                Assistant_State().layout.pin_flow_idx = static_cast<int>(chunk_at);
            }
        }
        Assistant_State().layout.has_a2ui_content = true;
        if (!Assistant_State().layout.pages.empty() &&
            Assistant_State().layout.page_flow_begin.size() == Assistant_State().layout.pages.size()) {
            while (Assistant_State().layout.flow_first_page.size() < Assistant_State().layout.flow.size()) {
                Assistant_State().layout.flow_first_page.push_back(-1);
            }
            reflow_from_page = Assistant_RebuildPagesTail();
        } else {
            Assistant_RebuildPages();
        }
        if (Assistant_TrimFlowToMaxPages()) {
            reflow_from_page = 0;
        }
        int pin_page = -1;
        if (Assistant_State().layout.pin_flow_idx >= 0 &&
            static_cast<size_t>(Assistant_State().layout.pin_flow_idx) <
                Assistant_State().layout.flow_first_page.size()) {
            pin_page =
                Assistant_State().layout.flow_first_page[static_cast<size_t>(Assistant_State().layout.pin_flow_idx)];
        }
        Assistant_State().layout.page_index = AssistantFollowTailPageIndex(
            following_tail, jump_to_new, pin_page, page_before, Assistant_State().layout.pages.size());
        Assistant_ClampPageIndex();
        page_advanced = Assistant_State().layout.page_index != page_before;
    }
    // 跟隨翻頁屬離散事件，比照 jump_to_new 立即繪製（不受串流節流延遲）。
    PresentAppendUi(jump_to_new || page_advanced, reflow_from_page, true, has_assistant_append);
}

bool Assistant_ReplaceYunxinSpeech(FlowList&& chunk) {
    auto& st = Assistant_State();
    if (chunk.size() != 1 || chunk.front().kind != FlowKind::RichText) {
        return false;
    }
    if (st.stream.coalesce_pending && !st.stream.coalesce_buf.empty()) {
        if (st.stream.coalesce_buf.back().kind != FlowKind::RichText) {
            return false;
        }
        st.stream.coalesce_buf.back() = std::move(chunk.front());
        return true;
    }
    bool repaint = false;
    {
        std::lock_guard<std::mutex> g(st.stream.session_mu);
        if (st.layout.flow.empty() || st.layout.flow.back().kind != FlowKind::RichText) {
            return false;
        }
        const bool following_tail = AssistantFollowingTail(st.layout.page_index, st.layout.pages.size());
        const int page_before = st.layout.page_index;
        st.layout.flow.back() = std::move(chunk.front());
        int reflow_from_page = Assistant_RebuildYunxinTextTail();
        if (Assistant_TrimFlowToMaxPages()) {
            reflow_from_page = 0;
        }
        st.layout.page_index =
            AssistantFollowTailPageIndex(following_tail, false, -1, page_before, st.layout.pages.size());
        Assistant_ClampPageIndex();
        repaint = st.layout.page_index >= reflow_from_page || st.layout.page_index != page_before;
    }
    auto* display = Board::GetInstance().GetDisplay();
    if (display != nullptr) {
        DisplayLockGuard lock(display);
        if (!lock) {
            return true;
        }
        if (ConversationPresentation::IsActive()) {
            if (repaint) {
                Assistant_RequestRenderCurrentPage();
            } else {
                Assistant_UpdatePageIndicator();
            }
            // S10：網易串流以尾項替換更新，同屬 assistant 追加，通知橋接。
            BridgeNotifyAssistantAppend();
        }
    }
    return true;
}

void CoalesceTimerCb(void* /*arg*/) {
    if (!TaskExecutor::Schedule([]() {
            FlowList chunk;
            {
                if (!Assistant_State().stream.coalesce_pending) {
                    return;
                }
                if (!ContentEpochAccepts(Assistant_State().stream.coalesce_epoch,
                                         Assistant_State().stream.content_epoch)) {
                    // 切換人員/清除後世代已遞增：佇列內容屬舊人員，丟棄不追加。
                    Assistant_State().stream.coalesce_pending = false;
                    Assistant_State().stream.coalesce_buf.clear();
                    return;
                }
                chunk = std::move(Assistant_State().stream.coalesce_buf);
                Assistant_State().stream.coalesce_pending = false;
                Assistant_State().stream.coalesce_buf.clear();
            }
            if (chunk.empty() || !ConversationPresentation::IsActive()) {
                return;
            }
            Assistant_AppendFlowAndShow(std::move(chunk), false);
        })) {
        // 保留合并缓存，队列暂满时重试最后一段回复的显示。
        auto* timer = Assistant_State().stream.coalesce_timer;
        if (timer != nullptr && ConversationPresentation::IsActive() &&
            esp_timer_start_once(timer, kStreamCoalesceUs) != ESP_OK) {
            ESP_LOGW(TAG, "coalesced text retry failed");
        }
    }
}

bool EnsureCoalesceTimer() {
    if (Assistant_State().stream.coalesce_timer != nullptr) {
        return true;
    }
    const esp_timer_create_args_t args = {
        .callback = &CoalesceTimerCb,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "as_coalesce",
        .skip_unhandled_events = true,
    };
    if (esp_timer_create(&args, &Assistant_State().stream.coalesce_timer) != ESP_OK) {
        Assistant_State().stream.coalesce_timer = nullptr;
        return false;
    }
    return true;
}

void Assistant_QueueOrShowChunk(FlowList&& chunk, bool jump_to_new, uint32_t epoch) {
    if (chunk.empty()) {
        return;
    }
    if (!ContentEpochAccepts(epoch, Assistant_State().stream.content_epoch)) {
        // 訊息進入後發生切換人員/清除：屬舊人員工作階段，丟棄不串入新畫面。
        ESP_LOGD(TAG, "ingest dropped: stale epoch %u != %u", static_cast<unsigned>(epoch),
                 static_cast<unsigned>(Assistant_State().stream.content_epoch));
        return;
    }
    // 用户开口 / 回放：立刻排版；assistant 流式合并，避免主循环被每包堵住
    if (jump_to_new || Assistant_State().layout.replaying_history) {
        if (Assistant_State().stream.coalesce_pending) {
            FlowList merged = std::move(Assistant_State().stream.coalesce_buf);
            Assistant_State().stream.coalesce_buf.clear();
            Assistant_State().stream.coalesce_pending = false;
            if (Assistant_State().stream.coalesce_timer != nullptr) {
                esp_timer_stop(Assistant_State().stream.coalesce_timer);
            }
            if (!merged.empty()) {
                Assistant_AppendFlowAndShow(std::move(merged), false);
            }
        }
        Assistant_AppendFlowAndShow(std::move(chunk), jump_to_new);
        return;
    }
    if (Assistant_State().stream.coalesce_buf.empty()) {
        Assistant_State().stream.coalesce_epoch = epoch;
    } else if (!ContentEpochAccepts(Assistant_State().stream.coalesce_epoch, epoch)) {
        // 佇列中殘留舊世代內容（理論上清除時已清空）：整批丟棄後以新世代重新起佇列。
        Assistant_State().stream.coalesce_buf.clear();
        Assistant_State().stream.coalesce_epoch = epoch;
    }
    AppendMessageItems(Assistant_State().stream.coalesce_buf, std::move(chunk));
    Assistant_State().stream.coalesce_pending = true;
    if (!EnsureCoalesceTimer()) {
        Assistant_AppendFlowAndShow(std::move(Assistant_State().stream.coalesce_buf), false);
        Assistant_State().stream.coalesce_pending = false;
        return;
    }
    esp_timer_stop(Assistant_State().stream.coalesce_timer);
    if (esp_timer_start_once(Assistant_State().stream.coalesce_timer, kStreamCoalesceUs) != ESP_OK) {
        Assistant_AppendFlowAndShow(std::move(Assistant_State().stream.coalesce_buf), false);
        Assistant_State().stream.coalesce_pending = false;
    }
}

void Assistant_ReplayHistoryFromStore(const std::string& person_id) {
    if (!assistant_chat_store_is_ready()) {
        ESP_LOGD(TAG, "history: no store (no SD or init skipped)");
        return;
    }

    /* Stream: store frees each file buf after the visitor returns. Parse here so
     * we never hold 40 JSON blobs (~192KB) plus a cJSON tree at once. Extra RAM
     * is one file (≤24KB) + one parse tree, then only FlowItem text (UI state). */
    struct Acc {
        FlowList chunk;
        unsigned ok = 0;
        unsigned skip = 0;
        unsigned other_person = 0;
        std::string person_id;
    } acc;
    acc.person_id = person_id;

    Assistant_State().layout.replaying_history = true;
    const esp_err_t err = assistant_chat_store_for_each(
        [](const char* json, size_t len, void* ctx) -> bool {
            auto* a = static_cast<Acc*>(ctx);
            // 依紀錄人員標記過濾：只回放目標人員自己的紀錄（無標記舊紀錄視為 default）。
            if (!HistoryRecordMatchesPerson(json, a->person_id)) {
                a->other_person++;
                return true;
            }
            cJSON* root = cJSON_Parse(json);
            if (root == nullptr) {
                ESP_LOGW(TAG, "history skip: parse fail len=%u", static_cast<unsigned>(len));
                a->skip++;
                return true;
            }
            FlowList part;
            const IngestResult r = Assistant_IngestA2uiMessage(root, part);
            cJSON_Delete(root);
            if (r != IngestResult::kAppended || part.empty()) {
                a->skip++;
                return true;
            }
            AppendMessageItems(a->chunk, std::move(part));
            a->ok++;
            return true;
        },
        &acc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "history load: %s", esp_err_to_name(err));
        Assistant_State().layout.replaying_history = false;
        return;
    }
    if (acc.ok == 0) {
        ESP_LOGD(TAG, "history: empty (skip=%u other_person=%u)", acc.skip, acc.other_person);
        Assistant_State().layout.replaying_history = false;
        return;
    }

    ESP_LOGD(TAG, "history replay %u record(s) skip=%u other_person=%u", acc.ok, acc.skip, acc.other_person);
    if (!acc.chunk.empty()) {
        // 进页回放落在末条所在页（最近一轮）
        Assistant_AppendFlowAndShow(std::move(acc.chunk), true);
    }
    Assistant_State().layout.replaying_history = false;
}
