#pragma once

// C 混合橋接第 1 項（橋接本體）：voice-c-bridge-lifecycle-design.md。
//
// 橋接專屬狀態 BridgeContext（選取範圍拷貝＋答案快照，皆為值／std::string，
// 不引用 flow、不持有 LVGL 指標），以及對話畫面下的答案覆蓋頁（掛在
// AssistantScreen scr 之下，不是閱讀頁 s_panel；D1）。
//
// 本項範圍（第 1 項）：
//  - 語音問照舊走語音會話；對話畫面〔看全文〕鈕把最新 assistant turn
//    快照進覆蓋頁；覆蓋頁〔回對話追問〕跳回同一會話（權威檢查，死了變灰＋提示，
//    不原地重建）；覆蓋頁〔存成備註〕沿用現行「寫完關頁」行為（第 4 項改留頁）。
// 第 3 項（本檔後補）：C4 會話狀態行——看門每 1 秒更新「對話進行中
// （約 X 分鐘／秒後結束）」／「對話已結束」，死了〔回對話追問〕變灰（LV_OPA_50
// ＋ LV_STATE_DISABLED，點了無效且看得出無效）；剩餘時間估算自
// ConversationController::LastActivityUs()（設計 §3.3），拿不到時只顯示
// 兩態。點〔回對話追問〕的權威檢查＋Toast 仍為第二道防線。
// 第 7 項（本檔後補，Abel 2026-12-11 10:04 定案 (a)）：關覆蓋頁時 Toast
// 「已回書本，對話已結束」（新字串 BOOK_AI_BACK_TO_BOOK_ENDED，三語）。
// 唯一觸發點是 BridgeCloseOverlay()（〔關閉〕鈕＋第一次返回皆匯入此處）；
// 對話隨既有收尾結束（BridgeReset()＋ScreenNavigateBack()→UNLOADED→
// StopSession()），不新增常駐狀態、不做 (b) 的會話保留／「回到對話」入口。
// 待機（BridgeCloseOverlayForStandby）與文字問答案頁關頁不走這裡，不誤發。
// 第 8 項（本檔後補）：覆蓋頁追問鈕改名〔回對話追問〕（舊名〔再問〕，UX 評估
// 建議 8）。只改顯示文字與相關註解：語言字串 BOOK_AI_ASK_AGAIN 三語皆改
// （繁「回對話追問」／簡「回对话追问」／英 "Back to chat"）；變灰邏輯、
// 權威檢查、Toast 文字不動。字串鍵名、OnAskAgain()、s_overlay_ask_again_btn
// 等內部識別子不改（非顯示文字，改名無使用者可見效益）。寬度驗算：UI 字
// 30px，「回對話追問」五字約 150px；最窄情況為動作列三顆鈕（存成備註＋
// 追問＋關閉）每顆約 212px，餘裕約 62px，裝得下；英文 "Back to chat"
// 約 180px 亦裝得下（"Continue in chat" 約 240px 會超 212px，故不取）。
// 第 5 項（本檔後補）：朗讀／停止鈕顯示閘門——查證結果為 C4 與文字問答案頁
// 皆無〔朗讀〕／〔停止播音〕鈕（線框圖〔停止 ■〕未實作），故不生隱藏鈕，
// 只留 BridgeContext::read_aloud_playing 旗標＋BridgeSetReadAloudPlaying()／
// BridgeReadAloudPlaying()，預設 false＝不顯示；顯示判斷見
// BridgeShowReadAloudStopButton()（book_voice_bridge_snapshot.h，主機可測）。
// 第 4 項（本檔後補）：覆蓋頁〔存成備註〕存完留頁（R9／R10）——寫盤成功後
// 不 ClosePanel，Toast「已存成備註」（新字串 BOOK_AI_NOTE_SAVED）；失敗
// 留頁、提示沿用 ApplyNoteSave 現有機制；BridgeContext 與看門計時器不動。
// 文字問答案頁〔存成備註〕維持「寫完關頁」（U6，待 Abel 定案是否一起改）。

#include <cstdint>
#include <string>
#include <lvgl.h>
#include "business/conversation/conversation_controller.h"  // SessionEndedReason（看守二，BridgeOnSessionEnded 簽名用）
#include "business/reader/book_bookmarks.h"

/** @brief D4：橋接專屬狀態，唯一的選取持有者（接手點見 BridgeCaptureFromReadingAi） */
struct BridgeContext {
    BookSourceRange sel_range;   // 拷貝（值型別，非指標）
    bool has_sel_range = false;
    std::string scope_text;      // 拷貝：選取／整頁完整文字（存備註 excerpt、覆蓋頁原文用，無上限）
    // 脈絡卡改版：重送 reading-context 用的有界副本。scope_text 未超
    // 送出上限 8000 bytes 時留空、重送直接用 scope_text（RAM 增量 0）；
    // 超限時存 UTF-8 邊界截斷的 8000 bytes 副本（與實際送出的那份
    // 相同）。BridgeReset() 隨整份 BridgeContext 釋放。
    std::string context_text;
    std::string book_title;
    std::string person_id;  // 脈絡歸屬人員；切換人員時更新並重送（BridgeOnPersonResolved）
    std::string answer;          // 拷貝：答案快照（D5，點〔看全文〕時從 flow 取）
    std::string question;        // 拷貝：最近一則使用者 turn（stt），無則空（第 2 項）
    uint32_t session_generation = 0;  // 接手時的會話代次（防舊快照混入新會話）
    // 第 3 項：橋接快取的最後活動時間（esp_timer_get_time()，微秒）。
    // 看門每 tick 自 ConversationController::LastActivityUs() 更新；
    // 0 表示拿不到（控制器尚未記錄），狀態行顯示不帶估算的「對話進行中」。
    // BridgeReset() 歸零。
    int64_t last_activity_us = 0;
    // 本輪是否為閱讀語音問會話（脈絡卡／〔看全文〕鈕／問候顯隱的
    // 出現條件，見 BridgeIsReadingVoiceSession）。只由
    // BridgeCaptureFromReadingAi() 在 S2 成功接手時立旗；BridgeReset()
    // （UNLOADED／關覆蓋頁）以全新 BridgeContext{} 覆寫歸零。
    // 一般語音對話從不立旗，脈絡卡永遠不出現、問候照常顯示。
    // 注意：AI 鍵長按自閱讀頁直開對話（RequestOpenAssistantFromBook，不經
    // S2、不送上下文）不立旗——該路徑不在 C 流程內，脈絡卡不出現（已知邊界，
    // 見實機重測卡 §12）。
    bool reading_voice_session = false;
    bool overlay_open = false;
    // 第 5 項：朗讀播放狀態閘門（UX 評估建議 5）。預設 false＝朗讀後端未完成
    // ＝C4 覆蓋頁與文字問答案頁皆不出現〔朗讀〕／〔停止播音〕鈕（查證：
    // 兩頁目前皆無此類按鈕，線框圖 C4 的〔停止 ■〕未被實作出來；本項不憑空
    // 生一顆隱藏的鈕，只留此旗標＋BridgeShowReadAloudStopButton() 判斷）。
    // 後端完成後由播放殼翻旗標：開始播音 → BridgeSetReadAloudPlaying(true)
    // （覆蓋頁顯示〔停止播音〕），播完／停播 → false（鈕隱藏）。BridgeReset()
    // 與 BridgeCaptureFromReadingAi() 皆以全新 BridgeContext{} 覆寫，旗標歸零。
    bool read_aloud_playing = false;
};

/**
 * @brief D4 唯一接手點：在 ApplyAskResult(voice) 成功分支、ClosePanel() 之前呼叫。
 *
 * 深拷貝選取範圍＋範圍文字＋書名＋人員進 BridgeContext；接手完成後
 * ClosePanel() 愛清什麼清什麼，橋接不受影響。接手失敗（拷貝異常）時
 * has_sel_range = false、語音問答照常進行、〔存成備註〕不出現，並記 log。
 */
void BridgeCaptureFromReadingAi(const BookSourceRange& range, bool has_range, const std::string& scope_text,
                                const std::string& book_title, const std::string& person_id);

/**
 * @brief 第 5 項：朗讀播放狀態閘門（UX 評估建議 5）。
 *
 * 預設 false（朗讀後端未完成）：C4 覆蓋頁與文字問答案頁不出現任何
 * 〔朗讀〕／〔停止播音〕鈕。後端完成後由播放殼呼叫：開始播音傳 true
 * （覆蓋頁依 BridgeShowReadAloudStopButton() 顯示〔停止播音〕），
 * 播完／停播傳 false（鈕隱藏）。BridgeReset() 歸零。
 */
void BridgeSetReadAloudPlaying(bool playing);

/** @brief 本輪是否為閱讀語音問會話（脈絡卡等閱讀會話 UI 的出現條件） */
bool BridgeIsReadingVoiceSession();

/**
 * @brief 指示帶同步刷新：脈絡卡／提示行文案與顯隱＋問候顯隱＋
 * 〔看全文〕鈕文案／顯隱一次同步。
 *
 * 呼叫點：對話畫面 PTT 同步（AsyncSyncPttOverlay，裝置狀態每次翻轉
 * 經 UiPresentConversationState → SyncPttOverlay 走到）、SCREEN_LOADED、
 * 〔回對話追問〕跳回（CloseOverlayPanelOnly）、待機喚醒、會話結束回呼。
 * 各物件無效（畫面已卸載）時為 no-op。一般對話旗標未立，脈絡卡與
 * 〔看全文〕鈕維持隱藏、問候照常顯示。
 */
void BridgeRefreshHintBand();

/**
 * @brief 脈絡卡（Abel 2026-12-13 mockup 定案）：在對話畫面人員條下方
 * 建立邊框卡片＋卡片下方提示行（AssistantScreen::Create 末尾、
 * 〔看全文〕鈕之後呼叫）。
 *
 * 卡片內容：標題「已帶入選取文字」／「已帶入本頁文字」（依
 * has_sel_range）、節錄（選取原文上限 5 行／整頁開頭上限 4 行，
 * 正規化後標籤 LONG_DOT 截斷加刪節號）、書名小字靠右下（過長
 * 像素截斷）。提示行固定預留在卡片下方一行：會話結束顯示
 * 「對話已結束，按住說話將開始新對話」，重送失敗顯示
 * 「脈絡帶入失敗，本次不含書中文字」，其餘隱藏（BridgeCardNotice）。
 * 位置：x 左右各 UiSx(16)，頂緣在 body_top（狀態列＋人員條下緣）
 * 下 UiSy(8)；卡片固定不捲走，字幕區在卡片區下方（Create 以
 * BridgeContextCardZoneHeight 內縮 viewport 並下移正文）。
 * 初始隱藏；由 BridgeRefreshContextCard() 依 BridgeShowContextCard()
 * 顯示／隱藏。防重：已建立即返回。不攔截觸控（CLICKABLE 已清），
 * 點按落到下方的 page_hit 翻頁層。
 */
void BridgeAttachContextCard(lv_obj_t* scr, lv_coord_t body_top);

/**
 * @brief 依目前狀態顯示／隱藏脈絡卡與提示行，並更新提示文字。
 *
 * 只在閱讀語音問會話顯示（聆聽／播音／待命／結束皆常駐，不看
 * claim）；一般對話不顯示；離開經 BridgeReset() 歸零旗標與快取
 * 指標，不殘留。提示行依 BridgeCardNoticeFor 切換結束文案／
 * 重送失敗文案／隱藏。呼叫點：BridgeRefreshHintBand() 內一併刷新
 * （PTT 同步點＋〔回對話追問〕跳回＋待機喚醒皆涵蓋）。物件無效
 * （畫面已卸載）時為 no-op，但宣稱狀態機照樣推進。
 */
void BridgeRefreshContextCard();

/**
 * @brief 脈絡卡區高度（卡片頂間距＋卡片＋提示行＋下間距）。
 *
 * 對話畫面 Create 時若為閱讀語音問會話，正文 viewport_h 扣除此
 * 高度且正文下移同高，字幕在卡片下方分頁／跟隨尾端，卡片固定
 * 不被字幕捲走；一般對話回 0。卡片高度依節錄實際行數（上限
 * 選取 5 行／整頁 4 行）與書名列有無計算，與
 * BridgeAttachContextCard 同一組數字（共用 CardHeight 計算），
 * 提示行高度固定預留，結束／失敗文案出現時版面不跳動。
 */
lv_coord_t BridgeContextCardZoneHeight();

/**
 * @brief PTT 按下通知（觸控 PRESSED／BOOT 按下，對話畫面呼叫）。
 *
 * 結束狀態（或重送失敗／人員不一致／脈絡可能過 TTL 且首輪未開始）
 * 時，先非同步重送 reading-context（完整文字＋書名＋person_id，
 * 既有 ReadingAiContextSubmit 雙標頭端點），錄音照常進行不等待：
 * 重送與臂聽閾值＋說話＋ASR 並行，伺服器在新會話首輪注入前就位。
 * 重送失敗由卡片下方錯誤行明示，不假裝有脈絡。決策本體為純函式
 * BridgeShouldResendContext；非閱讀會話 no-op。只在 LVGL 執行緒呼叫
 * （觸控事件直呼；BOOT 按下經 ScreenLvAsync 投遞）。
 */
void BridgeOnPttPressDown();

/**
 * @brief 人員解析／切換通知（對話畫面人員流程呼叫）。
 *
 * 閱讀語音問會話中人員與脈絡歸屬不一致時（入口選人選了別人、
 * 工作中切換人員），更新 BridgeContext::person_id 為目前人員並
 * 立即非同步重送脈絡：伺服器脈絡鍵是 <MAC>|<person_id>，不重送
 * 新人員的首輪注入不到、卡片宣稱與實際歸屬不一致。切換本身已
 * 重建會話、首輪未開始，重送在按下說話前就位；失敗顯示卡片下
 * 錯誤行，下一次按住再試。同人或非閱讀會話 no-op。
 */
void BridgeOnPersonResolved(const std::string& person_id);

/** @brief 第 5 項：讀取朗讀播放狀態閘門（見 BridgeSetReadAloudPlaying） */
bool BridgeReadAloudPlaying();

/**
 * @brief 冪等清除整份 BridgeContext（字串＋選取＋答案），並停看門計時器。
 *
 * 掛接點（§9）：ReleaseReaderSessionForLeave()（與 BookReadingAiClose()
 * 並列）、對話畫面 UNLOADED、覆蓋頁關閉（選項 (a)）。不刪覆蓋頁面板
 * （面板生命週期歸畫面／DELETE guard 管）；不碰〔看全文〕鈕物件本身，
 * 只把快取指標歸空（鈕隨對話畫面生死）。
 */
void BridgeReset();

/**
 * @brief 看守二（設計 §3.2）：會話結束回呼的 LVGL 執行緒端。
 *
 * 只由 ConversationController 經 ScreenLvAsync 投遞呼叫（控制器在三條
 * 會話結束路徑收尾時發：通道關閉／網路錯誤／裝置端主動停）。S8 起回呼
 * 在接手（BridgeCaptureFromReadingAi）時即註冊、BridgeReset() 才註銷，
 * 不再只限覆蓋頁開著期間。收到時：覆蓋頁開著且尚未轉 S6 → 轉 S6
 * （狀態行「對話已結束」、〔回對話追問〕變灰、看門計時器停）；閱讀
 * 會話帶入宣稱仍成立 → 轉結束提示（卡片下提示行改結束文案）；
 * 兩者皆已處理 → 什麼都不做（冪等）。原因僅記 log。
 */
void BridgeOnSessionEnded(SessionEndedReason reason);

/**
 * @brief 橋接覆蓋頁是否開著（面板指標非空且 LVGL 物件仍有效） */
bool BridgeOverlayIsOpen();

/**
 * @brief 〔看全文〕入口：從 flow 快照最新 assistant turn，開答案覆蓋頁。
 *
 * 快照不到（flow 為空／無 assistant turn）時答案留空，覆蓋頁顯示
 * 「尚未收到答案文字」（§6.5），不 crash、不顯示上一輪殘留。
 * 開頁前做防重檢查（面板已開著即返回）。
 */
void BridgeOverlayOpen();

/**
 * @brief 覆蓋頁〔關閉〕／第一次返回（選項 (a) 語意，§8.1；第 7 項）：
 * 停看門計時器 → 刪面板 → BridgeReset() → Toast「已回書本，對話已結束」
 * → ScreenNavigateBack() 回閱讀頁（UNLOADED → StopSession() 結束會話）。
 * 唯一關頁 Toast 觸發點：〔關閉〕鈕與第一次返回（vk_home／頂端 vk_prev，
 * 兩條 key handler）皆匯入此函式；待機與文字問答案頁關頁不走這裡。
 */
void BridgeCloseOverlay();

/**
 * @brief S4：語音問已啟動回書（關覆蓋頁／對話介面返回鍵／PIN 取消
 * 退路），標記暫存選取等閱讀器重開完成後恢復。
 *
 * 回書走 ResumeReader 依 .pos 重建閱讀畫面並重開書，當下不能直接
 * 恢復選取（舊畫面將被刪）；標記後由書重開完成路徑
 * （BookSelectionRestoreAfterBookReopen）同書同頁才恢復。無暫存
 * （整頁語音問、編輯器入口、一般對話）時 no-op。BridgeCloseOverlay
 * 內部已呼叫；對話介面其他回書路徑在導覽前呼叫。
 */
void BridgeMarkReturnToBook();

/**
 * @brief 待機前關覆蓋頁（§7 R6）：停看門計時器 → 刪面板 → BridgeReset()，
 * 不導覽（待機收尾本身會 StopSession()；喚醒是新會話，不恢復覆蓋頁）。
 * S8：覆蓋頁未開時不再是 no-op——閱讀會話帶入宣稱轉結束提示，喚醒後
 * 提示行顯示「對話已結束…」（喚醒的新會話脈絡待按住重送）。
 */
void BridgeCloseOverlayForStandby();

/**
 * @brief 覆蓋頁內翻頁（vk_prev／vk_next，§2.4）。
 * dir < 0 上一頁、> 0 下一頁。已在頂端再按上一頁時回傳 false
 * （呼叫端依 B 語意關閉覆蓋頁）；其餘回傳 true。
 */
bool BridgeOverlayScrollBy(int dir);

/**
 * @brief 在對話畫面建立〔看全文〕鈕（AssistantScreen::Create 末尾呼叫）。
 *
 * 放在正文區右下角、PTT 熱區之上（底部 64px 為 PTT 熱區且在最前景，
 * 鈕底緣須高於熱區頂緣）；body_bottom 由呼叫端傳入正文底緣
 * （VER - FooterH - PageIndH），橋接不碰對話畫面的私有版面常數。
 * 初始隱藏，由 BridgeRefreshFullTextButton() 依 BridgeShowFullTextButton()
 * 顯示／隱藏（Abel 2026-12-12 定案：限閱讀語音問會話且已有答案 turn，
 * 一般語音對話不出現）。防重：已建立即返回。
 */
void BridgeAttachFullTextButton(lv_obj_t* scr, lv_coord_t body_bottom);

/** @brief 閱讀語音問會話且 flow 有已完成的 assistant turn 時，顯示〔看全文〕鈕 */
void BridgeRefreshFullTextButton();

/**
 * @brief S9＋脈絡卡改版：正文底部保留帶實際高度（〔看全文〕鈕帶，
 * 設計高 60，UiSy 縮放）。
 *
 * 對話畫面 Create 時若為閱讀語音問會話，正文 viewport_h 扣除此
 * 高度（頂部另扣 BridgeContextCardZoneHeight），字幕尾行不被
 * 〔看全文〕鈕遮住；一般對話不扣。原底部指示行已由置頂脈絡卡
 * 取代，不再佔底部高度。
 */
lv_coord_t BridgeHintBandHeight();

/**
 * @brief 問候畫面目前是否應顯示（脈絡卡改版）。
 *
 * 依 BridgeShowIdleGreeting／BridgeShowIdleFeatures：閱讀語音問
 * 會話全程隱藏問候標題區、右側直排「長按對話」與三功能區塊
 * （旅遊助手／探索世界／陪伴聊天），畫面只留人員條、脈絡卡、
 * 字幕區與按住說話鈕；離開閱讀會話重進一般對話後恢復。
 * 對話畫面 Create 建問候畫面時取初始值，之後由
 * BridgeRefreshHintBand() 同步點刷新顯隱。
 */
bool BridgeIdleGreetingVisible();
bool BridgeIdleFeaturesVisible();

/**
 * @brief S10：assistant 文字追加通知（flow 追加路徑呼叫，顯示鎖內）。
 *
 * 記錄最後追加時間供串流判斷（BridgeAnswerStreamingLikely）；覆蓋頁
 * 開著時標記快照後有新內容並即時更新狀態行尾綴；同步刷新〔看全文〕
 * 鈕文案（串流中改〔看目前內容〕）。非閱讀會話 no-op。
 */
void BridgeNotifyAssistantAppend();

/**
 * @brief 從 flow 快照最新 assistant turn 進 BridgeContext::answer（D5）。
 * 供 BridgeOverlayOpen() 使用；回傳是否快照到非空答案。
 */
bool BridgeSnapshotAnswer();

/**
 * @brief 第 2 項：從 flow 快照「產生最新一則 assistant turn 的那則使用者
 * turn」（stt 辨識文字）進 BridgeContext::question（D5，同答案快照路徑）。
 * 供 BridgeOverlayOpen() 使用；拿不到時 question 留空、回傳 false，
 * 覆蓋頁省略「你的問題」行，不拿選取文字冒充。
 */
bool BridgeSnapshotQuestion();
