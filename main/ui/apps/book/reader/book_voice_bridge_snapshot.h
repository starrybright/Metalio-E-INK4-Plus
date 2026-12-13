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
 * @brief S8：帶入內容宣稱狀態（脈絡卡下提示行查會話存活）。
 *
 * 純函式狀態機，主機可測。問題（第二輪 review §7）：只看閱讀會話
 * 旗標，會話逾時／拜拜／斷線／待機喚醒後仍宣稱「已帶入」，按住說話開的
 * 其實是新會話、上下文已消耗或過期。
 *  - kClaimed：接手後（或重送成功後）、會話尚未結束，脈絡已帶入，
 *    卡片下不掛提示行。
 *  - kEnded：收到會話結束通知（看守二回呼）或待機暫停，卡片下改顯示
 *    「對話已結束，按住說話將開始新對話」（不再暗示延續舊會話）；
 *    下一次按住先重送脈絡再開新會話首輪。
 *  - kEndedIdle：結束後已觀察到裝置回待命。與 kEnded 分開是為了分辨
 *    「goodbye 到達但舊答案還在播音」與「使用者已按住開始新對話」：
 *    前者裝置仍 Speaking，不可把結束提示立刻收掉。
 *  - kGone：結束後使用者已開始新對話（裝置聆聽／播音），結束文案
 *    收掉；脈絡卡仍在（重送成功時 claim 已回 kClaimed，kGone 只剩
 *    重送失敗／未及重送的過渡態，失敗另有錯誤行明示）。
 * 轉移只由事件驅動（結束回呼／待機／裝置狀態翻轉時的刷新），不輪詢
 * SessionStateForBridge()：連線預開期間通道未開，該查詢會回 kEnded，
 * 輪詢會在進頁初期誤判結束（見 conversation_controller.cc 註解）。
 */
enum class BridgeContextClaim : uint8_t { kClaimed, kEnded, kEndedIdle, kGone };

inline BridgeContextClaim BridgeContextClaimOnSessionEnded(BridgeContextClaim claim) {
    // 脈絡卡改版：kGone（結束後已開始新對話、脈絡已重送或重送失敗）與
    // kEndedIdle（喚醒後新會話未開口即逾時）再次結束時也要回到 kEnded，
    // 卡片下結束行才會再出現、下一次按住才會再重送。呼叫端只在閱讀
    // 語音問會話呼叫（BridgeOnSessionEnded／待機守門），一般對話的
    // kGone 初始態不會被誤轉。
    return BridgeContextClaim::kEnded;
}

inline BridgeContextClaim BridgeContextClaimOnDeviceState(BridgeContextClaim claim, bool is_idle,
                                                          bool is_listening_or_speaking) {
    if (claim == BridgeContextClaim::kEnded && is_idle) {
        return BridgeContextClaim::kEndedIdle;
    }
    if (claim == BridgeContextClaim::kEndedIdle && is_listening_or_speaking) {
        return BridgeContextClaim::kGone;
    }
    return claim;
}

/**
 * @brief S10：答案是否可能仍在串流（〔看全文〕改〔看目前內容〕的判斷）。
 *
 * 純函式，主機可測。可取得訊號只有兩個，皆非權威的「串流結束」事件：
 *  - 裝置播音中（is_speaking）：TTS 還在播，後面可能還有句子；但本機
 *    播音關閉（先看文字）時裝置不進 Speaking，單靠它會漏判。
 *  - 最近有 assistant 文字追加（last_append_us）：追加後 quiet_us 內
 *    視為生成中；句子間隔超過 quiet 時可能短暫誤判完成，屬保守方向
 *    的反面，故 quiet 取 4 秒（串流合併窗 0.4 秒、句子生成間隔通常
 *    短於此）。誤判「生成中」只是按鈕文案保守，不誤導；誤判「完成」
 *    由覆蓋頁狀態行的「有新內容」提示兜底（見下）。
 * last_append_us <= 0（本輪尚無追加）且未播音 → false。
 */
constexpr int64_t kBridgeStreamingQuietUs = 4000000LL;  // 4 秒無追加視為串流結束

inline bool BridgeAnswerStreamingLikely(bool is_speaking, int64_t last_append_us, int64_t now_us,
                                        int64_t quiet_us = kBridgeStreamingQuietUs) {
    if (is_speaking) {
        return true;
    }
    if (last_append_us <= 0) {
        return false;
    }
    return now_us - last_append_us < quiet_us;
}

/**
 * @brief S10：覆蓋頁狀態行尾綴提示種類。
 *
 * 純函式，主機可測。覆蓋頁是開頁當下的一次快照（D5），不自動更新：
 *  - kGenerating：串流可能未結束，快照是未完成的「目前內容」，存成
 *    備註存的也是半截——狀態行明示，讓使用者知道未完成。
 *  - kNewContent：串流已停、但快照之後有新追加，畫面不是最新內容，
 *    重新開啟〔看全文〕可更新。
 *  - kNone：快照即完整最新內容，不加尾綴。
 * 兩者同時成立時取 kGenerating（未完成是更重要的事實；串流停下後
 * 看門下一個 tick 自然切到 kNewContent）。
 */
enum class BridgeOverlayNotice : uint8_t { kNone, kGenerating, kNewContent };

inline BridgeOverlayNotice BridgeOverlayContentNotice(bool streaming_likely,
                                                      bool new_content_since_snapshot) {
    if (streaming_likely) {
        return BridgeOverlayNotice::kGenerating;
    }
    if (new_content_since_snapshot) {
        return BridgeOverlayNotice::kNewContent;
    }
    return BridgeOverlayNotice::kNone;
}

// S9＋脈絡卡改版：正文底部保留帶設計高度（397 邏輯座標）只剩
// 〔看全文〕鈕帶 60（鈕高 52＋下距 8）。原底部帶入指示行已由置頂
// 脈絡卡取代，不再佔底部；閱讀會話時正文 viewport 底部內縮此高度，
// 字幕尾行不被〔看全文〕鈕遮住，頂部另扣脈絡卡區
// （BridgeContextCardZoneHeight）。韌體端以 UiSy 縮放
// （BridgeHintBandHeight），與按鈕實際位置同一組數字。
constexpr int kBridgeHintBandDesignH = 52 + 8;

/**
 * @brief 脈絡卡顯示判斷（Abel 2026-12-13 mockup 定案「依建議進行」）。
 *
 * 純函式，主機可測。閱讀語音問會話在人員條下方常駐邊框卡片：標題
 * 「已帶入選取文字」／「已帶入本頁文字」＋節錄＋書名小字，取代原
 * 底部指示行（只有書名、看不出帶了什麼）。
 *  - reading_voice_session 立旗才顯示，一般語音對話永遠不顯示。
 *  - 不看 claim：會話結束、待機喚醒、結束後重送開始新對話，卡片
 *    都留在原位（固定不捲走，字幕區在卡片下方）；結束狀態改由
 *    卡片下方一行結束文案表達（BridgeCardNotice），不收卡片，
 *    版面不跳動。
 *  - 覆蓋頁開著時不顯示（全屏面板蓋住，且覆蓋頁自有原文／範圍
 *    標示）；〔回對話追問〕跳回時刷新即恢復。
 *  - 離開經 BridgeReset() 歸零旗標，不殘留到下次一般對話；新一輪
 *    閱讀語音問接手覆蓋舊卡片內容。
 */
inline bool BridgeShowContextCard(bool reading_voice_session, bool overlay_open) {
    return reading_voice_session && !overlay_open;
}

/**
 * @brief 問候畫面（問候標題區＋右側直排「長按對話」＋功能區塊）
 * 顯示判斷（脈絡卡改版，取代 2026-12-13 只隱藏三功能區塊的定案）。
 *
 * 純函式，主機可測。閱讀語音問會話中問候標題（服務商名／「你好，
 * 我是你的智慧助手」／「有什麼可以幫你？」）、右側直排「長按對話」
 * 與三功能區塊（旅遊助手／探索世界／陪伴聊天）都是噪音，且與置頂
 * 脈絡卡搶版面，整組隱藏；畫面只留人員條、脈絡卡、字幕區、
 * 〔看全文〕鈕與按住說話鈕。
 *  - 一般對話（未立旗）照常顯示。
 *  - 閱讀會話全程隱藏（不看 claim：結束、喚醒、重送後的新對話
 *    都仍是閱讀會話，卡片還在，問候不回來）。
 *  - 離開閱讀會話（BridgeReset 歸零旗標）重進一般對話後恢復。
 * 覆蓋頁開著時不另判斷：全屏面板蓋住問候畫面，隱藏狀態維持即可。
 */
inline bool BridgeShowIdleGreeting(bool reading_voice_session) {
    return !reading_voice_session;
}

inline bool BridgeShowIdleFeatures(bool reading_voice_session) {
    return !reading_voice_session;
}

/**
 * @brief 脈絡卡下方提示行種類（脈絡卡改版）。
 *
 * 純函式，主機可測。提示行位置固定預留在卡片下方（版面不跳動），
 * 只切換文字／顯隱：
 *  - kEnded：會話已結束（S8 語意保留），顯示「對話已結束，按住
 *    說話將開始新對話」；下一次按住說話會先重送脈絡再開新會話。
 *    優先序最高：重送曾失敗、會話又結束時，下一次按住本來就會
 *    重試重送，結束文案才是當下要講的事。
 *  - kResendFailed：脈絡重送失敗且會話仍在（或新會話已開始），
 *    顯示「脈絡帶入失敗，本次不含書中文字」，不假裝有脈絡；
 *    使用者仍可繼續無脈絡對話或離開，下一次按住（會話結束後）
 *    會再試重送。
 *  - kNone：脈絡已帶入且會話進行中，不顯示。
 */
enum class BridgeCardNotice : uint8_t { kNone, kEnded, kResendFailed };

inline BridgeCardNotice BridgeCardNoticeFor(BridgeContextClaim claim, bool resend_failed) {
    if (claim == BridgeContextClaim::kEnded || claim == BridgeContextClaim::kEndedIdle) {
        return BridgeCardNotice::kEnded;
    }
    if (resend_failed) {
        return BridgeCardNotice::kResendFailed;
    }
    return BridgeCardNotice::kNone;
}

/**
 * @brief 脈絡重送決策（脈絡卡改版）：結束狀態按住說話先重新 POST
 * reading-context，成功後新會話首輪才有脈絡。
 *
 * 純函式，主機可測。伺服器脈絡 TTL 300 秒、consume-once、鍵
 * <MAC>|<person_id>，只在新會話第一輪 chat() 注入；會話閒置約
 * 150 秒結束後，原脈絡已被消耗或過期，按住說話開的新會話沒有
 * 脈絡，必須重送完整文字＋書名＋person_id。
 * 觸發時機是 PTT 按下（觸控 PRESSED／BOOT 按下），不是臂聽完成：
 * 重送是非同步 HTTP，與臂聽閾值（500ms）＋說話＋ASR 並行，不卡
 * 錄音路徑；脈絡在首輪送出前（伺服器處理第一輪時）已就位。
 * 決策：
 *  - 非閱讀會話、覆蓋頁開著、無脈絡文字、已有重送在途 → 不送。
 *  - claim 已結束（kEnded／kEndedIdle）→ 送（下一次開口是新會話
 *    首輪，注入點在前方）。
 *  - 重送曾失敗／人員已切換（person_id 不一致）／脈絡已放太久
 *    可能過 TTL（context_stale）→ 只在本會話首輪尚未開始時送：
 *    首輪已過的會話再送，脈絡只會擱置到下一個會話（可能是不相干
 *    的一般對話）首輪被注入，是洩漏不是修復；等本會話結束、
 *    claim 轉 kEnded 後，下一次按住自然重送。
 */
inline bool BridgeShouldResendContext(bool reading_voice_session, bool overlay_open,
                                      BridgeContextClaim claim, bool resend_failed,
                                      bool person_mismatch, bool context_stale,
                                      bool first_turn_started, bool resend_in_flight,
                                      bool has_context_text) {
    if (!reading_voice_session || overlay_open || !has_context_text || resend_in_flight) {
        return false;
    }
    if (claim == BridgeContextClaim::kEnded || claim == BridgeContextClaim::kEndedIdle) {
        return true;
    }
    if (first_turn_started) {
        return false;
    }
    return resend_failed || person_mismatch || context_stale;
}

// 脈絡完整文字保存上限：與 reading_ai.cc 送出上限 kMaxSelectedBytes
// 同為 8000 bytes——保存的正是實際送出的那份（UTF-8 邊界截斷），
// 重送不增不減。BridgeContext::scope_text 本來就存完整選取／整頁
// 文字（無上限，備註摘錄與覆蓋頁原文用）；scope_text 未超限時
// 重送直接用它、不另存一份（RAM 增量 0），超限時才另存截斷副本
// context_text（≤8000 bytes，BridgeReset 釋放）。
constexpr size_t kBridgeMaxContextBytes = 8000;
// 伺服器脈絡 TTL 300 秒；放超過 240 秒未開口視為可能過期，按下時
// 重送（留 60 秒餘裕給傳輸與首輪處理）。只在首輪未開始時適用
// （BridgeShouldResendContext 的 context_stale）。
constexpr int64_t kBridgeContextStaleSec = 240;
// 脈絡卡節錄文字上限：卡片最多 5 行，470 內寬約 24 個全形字／行，
// 5 行約 120 字（360 bytes）；拉丁字母約 50 字／行，5 行約 250
// bytes。900 bytes 足夠填滿卡片，超出部分標籤以刪節號截斷，
// 不把 8000 bytes 全塞進 LVGL 標籤排版。
constexpr size_t kBridgeCardExcerptMaxBytes = 900;

/** @brief 脈絡卡節錄行數上限：選取原文 5 行、整頁開頭節錄 4 行。 */
inline int BridgeCardExcerptMaxLines(bool has_sel_range) {
    return has_sel_range ? 5 : 4;
}

/**
 * @brief 脈絡卡節錄正規化（純函式，主機可測）。
 *
 * 選取／整頁原文含換行與段落空白，直接塞進卡片會浪費行數且版面
 * 不齊；節錄把連續空白（空白、tab、CR、LF、全形空白 U+3000）
 * 壓成單一空白並去頭尾，再以 UTF-8 邊界截斷到 max_bytes，截斷時
 * 末尾加刪節號「…」（U+2026，字型包已覆蓋；監視符號
 * ✓✗✕►♡♪♫ 不用）。行數截斷由標籤高度＋LONG_DOT 負責，
 * 本函式只保證文字有界、單段、UTF-8 完整。
 */
inline std::string BridgeNormalizeCardExcerpt(const std::string& text,
                                              size_t max_bytes = kBridgeCardExcerptMaxBytes);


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

// BridgeNormalizeCardExcerpt 實作（宣告見上方脈絡卡段；放在
// BridgeTruncateUtf8 之後才能用它截斷）。
inline std::string BridgeNormalizeCardExcerpt(const std::string& text, size_t max_bytes) {
    std::string out;
    out.reserve(std::min(text.size(), max_bytes));
    bool pending_space = false;
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        // 全形空白 U+3000（E3 80 80）與 ASCII 空白同等對待。
        const bool full_width_space = c == 0xE3 && i + 2 < text.size() &&
                                      static_cast<unsigned char>(text[i + 1]) == 0x80 &&
                                      static_cast<unsigned char>(text[i + 2]) == 0x80;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || full_width_space) {
            pending_space = !out.empty();
            i += full_width_space ? 3 : 1;
            continue;
        }
        if (pending_space) {
            out += ' ';
            pending_space = false;
        }
        // 逐 byte 拷貝多位元組字元（不解碼，UTF-8 邊界由截斷保證）。
        out += text[i];
        ++i;
        if (out.size() > max_bytes) {
            break;
        }
    }
    if (out.size() <= max_bytes) {
        return out;
    }
    // 截斷加刪節號：先退到 max_bytes 內再接「…」（3 bytes），
    // 總長不超過 max_bytes + 3；尾端若落在空白上先去掉。
    std::string cut = BridgeTruncateUtf8(out, max_bytes);
    while (!cut.empty() && cut.back() == ' ') {
        cut.pop_back();
    }
    cut += "\xE2\x80\xA6";  // …
    return cut;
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
