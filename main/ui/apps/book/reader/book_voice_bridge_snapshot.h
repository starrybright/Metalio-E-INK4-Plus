#pragma once

// C 混合橋接：答案快照純函式（voice-c-bridge-lifecycle-design.md §6.1、D5）。
//
// 無 ESP-IDF、無 LVGL 依賴，主機可測（tools/tests/test_bridge_snapshot.cc）。
// 韌體端以 FlowItem 轉接（book_voice_bridge.cc 的 FlowAccess），測試端以 stub
// 項目轉接；演算法本體同一份。
//
// 規則：
//  - 從 flow 尾端往回找最新一則 assistant turn：首個 span 為粗體 AI 前綴
//   （"AI："）的 RichText 項目。尾端若是使用者 turn（已追問、答案未到），
//    繼續往回找上一則已完成的 assistant turn（§6.2：顯示最新一則）。
//  - 找到後往回收集連續的 assistant 項目（播音中一句一項，MsgGap 分隔），
//    直到使用者前綴項目或其他種類（Header、Text、Image、無前綴 RichText
//    如卡片）為止；MsgGap 跳過。
//  - 跳過粗體前綴 span（"AI："），只取正文 span；項目之間以 "\n" 連接，
//    span 之間直接串接。
//  - UTF-8 安全截斷到 max_bytes（預設 16384，與 reading_ai.cc 同一上限）。
//  - 找不到 assistant turn 時回傳空字串（呼叫端顯示「尚未收到答案文字」）。
//  - 後向掃描上限 kBridgeMaxScanItems（防禦：flow 理論可達 1500 頁，
//    正常最新 turn 都在尾端數項內；超過上限視為找不到）。

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

constexpr size_t kBridgeMaxAnswerBytes = 16384;  // 與 reading_ai.cc kMaxAnswerBytes 相同
constexpr size_t kBridgeMaxQuestionBytes = 1024;  // 口述問題短；存進 BridgeContext 的上限
constexpr size_t kBridgeMaxScanItems = 1024;     // 後向掃描上限（項目數）
constexpr int64_t kBridgeSessionIdleTimeoutSec = 150;  // 伺服器端閒置關閉秒數
                                                       // （設計 §3.3）：韌體內沒有這個計時器，
                                                       // 僅供狀態行「約」估算，絕非精確倒數

/**
 * @brief C4 會話狀態行文字（設計 §3.3、UX 評估建議 3，第 3 項）。
 *
 * 純函式，主機可測；格式字串由呼叫端傳入語言字串（韌體端為
 * LangString_BOOK_AI_SESSION_*，測試端為 stub）。
 *  - 已結束 → ended_text（「對話已結束」）。
 *  - 活著且最後活動時間拿不到（<= 0）→ 不帶估算的 alive_text，絕不編造數字。
 *  - 活著且有最後活動時間 → 150 秒 − 經過秒數，帶「約」的估算：
 *    剩餘 > 60 秒顯示「約 X 分鐘後結束」（X 向下取整，150 秒即「約 2 分鐘」），
 *    其餘顯示「約 X 秒後結束」。
 *  - 估算歸零時不自行宣判死亡：權威檢查本 tick 已說活著，只退回不帶估算的
 *    alive_text；有新活動時估算自然恢復（下一個 tick 讀到更新的
 *    last_activity_us）。
 */
inline std::string BridgeSessionStatusText(bool alive, int64_t last_activity_us, int64_t now_us,
                                           const char* alive_text, const char* ended_text,
                                           const char* alive_min_fmt, const char* alive_sec_fmt) {
    if (!alive) {
        return ended_text != nullptr ? std::string(ended_text) : std::string{};
    }
    if (alive_text == nullptr) {
        return std::string{};
    }
    if (last_activity_us <= 0) {
        return std::string(alive_text);
    }
    int64_t elapsed_sec = (now_us - last_activity_us) / 1000000LL;
    if (elapsed_sec < 0) {
        elapsed_sec = 0;
    }
    const int64_t remaining = kBridgeSessionIdleTimeoutSec - elapsed_sec;
    if (remaining <= 0) {
        return std::string(alive_text);
    }
    char buf[128];
    if (remaining > 60) {
        if (alive_min_fmt == nullptr) {
            return std::string(alive_text);
        }
        std::snprintf(buf, sizeof(buf), alive_min_fmt, static_cast<int>(remaining / 60));
    } else {
        if (alive_sec_fmt == nullptr) {
            return std::string(alive_text);
        }
        // R15：倒數以 10 秒為單位（向上取整），狀態行不再每秒刷新墨水屏。
        const int64_t bucket = ((remaining + 9) / 10) * 10;
        std::snprintf(buf, sizeof(buf), alive_sec_fmt, static_cast<int>(bucket));
    }
    return std::string(buf);
}

/**
 * @brief 第 5 項：朗讀／停止鈕顯示閘門（UX 評估建議 5、設計 §3「朗讀」語意）。
 *
 * 純函式，主機可測；唯一顯示條件是「朗讀後端回報正在播放」
 * （BridgeContext::read_aloud_playing，見 book_voice_bridge.h）。
 *  - 後端未完成（playing == false）→ 不顯示：C4 覆蓋頁與文字問答案頁
 *    在後端完成前不得出現任何按了沒反應的播音鈕；線框圖 C4 畫的〔停止 ■〕
 *    未被實作出來，本項亦不憑空生一顆隱藏的鈕。
 *  - 播音進行中（playing == true）→ 只顯示〔停止播音〕；播完／停播後
 *    後端翻回 false，鈕即隱藏（可選 12「朗讀中」狀態行不在本項範圍）。
 * 接上方式（後端完成時）：覆蓋頁 action_row 依此函式決定是否建〔停止播音〕鈕，
 * 播放結束回呼呼叫 BridgeSetReadAloudPlaying(false) 後重建／隱藏該鈕；
 * 文字問答案頁（book_reading_ai.cc ApplyAskResult）同閘門。
 */
/**
 * @brief 第 6 項：C2 常駐提示行顯示判斷（UX 評估建議 6、設計 §2.1 S3／S7）。
 *
 * 純函式，主機可測；唯一顯示條件是「本輪是閱讀語音問會話，且覆蓋頁沒開，
 * 且裝置正處於可按住說話的狀態」：
 *  - 閱讀語音問會話（reading_voice_session）：BridgeCaptureFromReadingAi()
 *    在 S2 成功接手時立旗（BridgeContext::reading_voice_session），
 *    BridgeReset() 歸零。一般語音對話（首頁／其他入口進對話畫面）從不立旗，
 *    提示行不出現——對話畫面的聆聽 UI 雖共用，提示行只掛在閱讀問 AI 的會話上。
 *  - 聆聽中（is_listening，S3）或待命等待說話（is_idle，S7）時顯示：
 *    常駐＝只要處於這兩個狀態就顯示，不是 Toast。播音中（S4）與連線中不顯示——
 *    播音時使用者該聽答案、不是按住說話；連線中按住尚未生效（已有
 *    ASSISTANT_CONNECTING_HOLD 的 Toast 管那一段）。
 *  - 覆蓋頁開著時不顯示：覆蓋頁是閱讀狀態、PTT 已停用（設計 §2.4），
 *    且全屏面板本來就蓋住提示行。
 * 放開後提示行不消失（Idle 仍屬「等待說話」）：播音開始才隱藏，播完回
 * 待命又出現；實機重測卡按此寫明。
 */
inline bool BridgeShowPttHoldHint(bool reading_voice_session, bool overlay_open, bool is_listening,
                                  bool is_idle) {
    if (!reading_voice_session || overlay_open) {
        return false;
    }
    return is_listening || is_idle;
}

/**
 * @brief 帶入內容指示行顯示判斷（Abel 2026-12-12 定案）。
 *
 * 純函式，主機可測。語音問跳到對話畫面後，畫面原本與一般語音對話無異，
 * 看不出選取／本頁文字已帶入；指示行（「已帶入選取文字：《書名》」／
 * 「已帶入本頁文字：《書名》」）只掛在閱讀語音問會話上：
 *  - reading_voice_session 立旗才顯示，一般語音對話不顯示。
 *  - 與 PTT 提示行不同，不看裝置狀態：聆聽／播音／待命皆常駐，讓使用者
 *    隨時確認本輪帶了什麼進來；會話結束／離開經 BridgeReset() 歸零旗標，
 *    不殘留到下次一般對話。
 *  - 覆蓋頁開著時不顯示（全屏面板本來就蓋住，且覆蓋頁自有原文／範圍標示）。
 */
inline bool BridgeShowContextHint(bool reading_voice_session, bool overlay_open) {
    return reading_voice_session && !overlay_open;
}

/**
 * @brief 〔看全文〕鈕顯示判斷（Abel 2026-12-12 定案：限閱讀語音問會話）。
 *
 * 純函式，主機可測。舊判斷只看 flow 有無 assistant turn，一般語音對話
 * 也會出現〔看全文〕，點進去只有問答、標題還寫「問 AI」；改為閱讀語音問
 * 會話（reading_voice_session 立旗，含追問輪次）且已有答案 turn 才顯示。
 * 一般對話不立旗，永遠不出現；旗標由 BridgeReset() 歸零，不跨會話殘留。
 */
inline bool BridgeShowFullTextButton(bool reading_voice_session, bool has_assistant_turn) {
    return reading_voice_session && has_assistant_turn;
}

inline bool BridgeShowReadAloudStopButton(bool read_aloud_playing) {
    return read_aloud_playing;
}

/**
 * @brief 看守二：會話結束回呼是否應使覆蓋頁轉 S6（設計 §3.2、§3.5）。
 *
 * 純函式，主機可測；韌體端 BridgeOnSessionEnded()（book_voice_bridge.cc）
 * 以此為閘門。原因不影響判定（四種原因皆轉 S6，狀態行同為「對話已結束」，
 * 原因僅記 log），故不取原因參數。
 *  - 覆蓋頁沒開 → false（什麼都不做；對話畫面自己的狀態列本來就會回到待命）。
 *  - 已轉 S6（already_ended）→ false（冪等：同一會話結束重複投遞——
 *    網路錯誤＋通道關閉、goodbye＋通道關閉、裝置端收尾＋通道關閉——
 *    不重複轉態、不重複 Toast）。
 *  - 覆蓋頁開著且尚未轉 S6 → true。
 */
inline bool BridgeSessionEndedShouldTransition(bool overlay_open, bool already_ended) {
    return overlay_open && !already_ended;
}

// span 唯讀視圖：文字借用（不擁有）、粗體旗標。
struct BridgeSpanView {
    const char* text = nullptr;  // UTF-8，可為 nullptr（視為空）
    bool bold = false;
};

// flow 項目唯讀視圖（由轉接器從 FlowItem 或 stub 項目產生）。
struct BridgeFlowItemView {
    enum class Kind : uint8_t { kOther, kGap, kRichText };
    Kind kind = Kind::kOther;
    std::vector<BridgeSpanView> spans;  // 僅 kRichText 有意義
};

// UTF-8 安全截斷：不把多位元組字元切一半（與 book_reading_ai.cc 同款寫法）。
inline std::string BridgeTruncateUtf8(const std::string& text, size_t max_bytes) {
    if (text.size() <= max_bytes) {
        return text;
    }
    size_t end = max_bytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        --end;
    }
    return text.substr(0, end);
}

namespace bridge_snapshot_detail {

// 粗體前綴 span：文字等於指定前綴且 bold（AI：／使用者：皆同此形狀）。
inline bool IsBoldPrefixSpan(const BridgeSpanView& span, const char* prefix) {
    return span.bold && span.text != nullptr && prefix != nullptr && std::strcmp(span.text, prefix) == 0;
}

// 該項目是否為 assistant turn 的一項（RichText 且首 span 為粗體 AI 前綴）。
inline bool IsAssistantItem(const BridgeFlowItemView& view, const char* ai_prefix) {
    if (view.kind != BridgeFlowItemView::Kind::kRichText || view.spans.empty()) {
        return false;
    }
    return IsBoldPrefixSpan(view.spans.front(), ai_prefix);
}

// 該項目是否為使用者 turn 的一項（RichText 且首 span 為粗體使用者前綴）。
// 來源：伺服器 stt → SetDisplayMessage("user") → AddMessage 建 RichText
// （conversation_protocol.cc:205-218、assistant_ingest.cc:318-340；
// 小智與 Yunxin 皆走小智協定分支，ChatCloudUsesXiaozhiProtocol() 含 Yunxin）。
inline bool IsUserItem(const BridgeFlowItemView& view, const char* user_prefix) {
    if (view.kind != BridgeFlowItemView::Kind::kRichText || view.spans.empty()) {
        return false;
    }
    return IsBoldPrefixSpan(view.spans.front(), user_prefix);
}

// 全為 ASCII 空白（或空）即視為無文字：照片提問的 sender 項只有前綴、
// 無正文 span，須視為「拿不到問題文字」，不可顯示空行。
inline bool IsBlankText(const std::string& text) {
    for (const char c : text) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            return false;
        }
    }
    return true;
}

}  // namespace bridge_snapshot_detail

/**
 * @brief flow 是否含 assistant turn（供〔看全文〕按鈕顯示／隱藏）。
 *
 * 只做尋找階段：尾端往回第一個 assistant 項目即回傳 true；掃描上限內
 * 找不到回傳 false。不拷貝任何文字。
 */
template <typename It, typename Access>
bool BridgeHasAssistantTurn(It begin, It end, const char* ai_prefix, Access access) {
    size_t scanned = 0;
    auto rit = std::make_reverse_iterator(end);
    const auto rend = std::make_reverse_iterator(begin);
    for (; rit != rend && scanned < kBridgeMaxScanItems; ++rit, ++scanned) {
        if (bridge_snapshot_detail::IsAssistantItem(access(*rit), ai_prefix)) {
            return true;
        }
    }
    return false;
}

/**
 * @brief 從 flow 尾端快照最新一則 assistant turn 的正文（拷貝，不引用）。
 *
 * Access 為可呼叫物：access(item) 回傳 BridgeFlowItemView（by value）。
 * 找不到時回傳空字串。
 */
template <typename It, typename Access>
std::string BridgeSnapshotLatestAssistantTurn(It begin, It end, const char* ai_prefix, Access access,
                                              size_t max_bytes = kBridgeMaxAnswerBytes) {
    // 尋找階段：尾端往回找最新 assistant 項目。
    size_t scanned = 0;
    auto rit = std::make_reverse_iterator(end);
    const auto rend = std::make_reverse_iterator(begin);
    auto found = rend;
    for (; rit != rend && scanned < kBridgeMaxScanItems; ++rit, ++scanned) {
        if (bridge_snapshot_detail::IsAssistantItem(access(*rit), ai_prefix)) {
            found = rit;
            break;
        }
    }
    if (found == rend) {
        return std::string{};
    }
    // 收集階段：從該項目往回收集連續 assistant 項目（MsgGap 跳過，遇到
    // 使用者項目或其他種類即停）。
    std::vector<std::string> items_rev;
    size_t collected = 0;
    for (auto it = found; it != rend && collected < kBridgeMaxScanItems; ++it, ++collected) {
        const BridgeFlowItemView view = access(*it);
        if (view.kind == BridgeFlowItemView::Kind::kGap) {
            continue;
        }
        if (!bridge_snapshot_detail::IsAssistantItem(view, ai_prefix)) {
            break;
        }
        std::string item_text;
        for (const auto& span : view.spans) {
            if (bridge_snapshot_detail::IsBoldPrefixSpan(span, ai_prefix)) {
                continue;
            }
            if (span.text != nullptr) {
                item_text += span.text;
            }
        }
        items_rev.push_back(std::move(item_text));
    }
    std::string answer;
    for (auto it = items_rev.rbegin(); it != items_rev.rend(); ++it) {
        if (!answer.empty()) {
            answer += '\n';
        }
        answer += *it;
    }
    return BridgeTruncateUtf8(answer, max_bytes);
}

/**
 * @brief 從 flow 尾端快照「產生最新一則 assistant turn 的那則使用者 turn」
 * 的正文（拷貝，不引用），即 C4 頂部「你的問題」行的來源（設計 §6.1）。
 *
 * 先找最新 assistant 項目，再往回找它之前最近的使用者項目；連續的使用者
 * 項目（MsgGap 跳過）串起，遇到其他種類即停。找不到 assistant turn、或其前
 * 無使用者 turn、或使用者項目只有前綴無正文時回傳空字串——呼叫端省略該行，
 * 絕不拿選取文字或其他文字冒充問題文字。
 */
template <typename It, typename Access>
std::string BridgeSnapshotLatestUserTurn(It begin, It end, const char* user_prefix, const char* ai_prefix,
                                         Access access, size_t max_bytes = kBridgeMaxQuestionBytes) {
    // 尋找階段：尾端往回找最新 assistant 項目（與答案快照同一寫法）。
    size_t scanned = 0;
    auto rit = std::make_reverse_iterator(end);
    const auto rend = std::make_reverse_iterator(begin);
    auto found = rend;
    for (; rit != rend && scanned < kBridgeMaxScanItems; ++rit, ++scanned) {
        if (bridge_snapshot_detail::IsAssistantItem(access(*rit), ai_prefix)) {
            found = rit;
            break;
        }
    }
    if (found == rend) {
        return std::string{};
    }
    // 收集階段：從該 assistant 項目往回一格，收集連續的使用者項目
    // （MsgGap 跳過；遇到非使用者項目即停，避免取到更早輪次的問題）。
    std::vector<std::string> items_rev;
    size_t collected = 0;
    for (auto it = std::next(found); it != rend && collected < kBridgeMaxScanItems; ++it, ++collected) {
        const BridgeFlowItemView view = access(*it);
        if (view.kind == BridgeFlowItemView::Kind::kGap) {
            continue;
        }
        if (!bridge_snapshot_detail::IsUserItem(view, user_prefix)) {
            break;
        }
        std::string item_text;
        for (const auto& span : view.spans) {
            if (bridge_snapshot_detail::IsBoldPrefixSpan(span, user_prefix)) {
                continue;
            }
            if (span.text != nullptr) {
                item_text += span.text;
            }
        }
        items_rev.push_back(std::move(item_text));
    }
    if (items_rev.empty()) {
        return std::string{};
    }
    std::string question;
    for (auto it = items_rev.rbegin(); it != items_rev.rend(); ++it) {
        if (!question.empty()) {
            question += '\n';
        }
        question += *it;
    }
    if (bridge_snapshot_detail::IsBlankText(question)) {
        return std::string{};
    }
    return BridgeTruncateUtf8(question, max_bytes);
}
