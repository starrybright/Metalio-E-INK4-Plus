#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include "lvgl.h"
#include "book_bookmarks.h"
#include "reader_types.h"

/**
 * @brief P2 精确选取：命中判定与扩选（2.0.89.31）
 *
 * 命中判定重走光栅的行列推进，并逐字重放 DrawUtf8Line 的
 * ObserveTextGlyph slots/capacity 状态：两端对齐拉伸与行尾标点收紧
 * 会让「平均字宽 × 字序」估算偏数 px/字，不可使用。行高是整
 * 数均分、每行不一定相等，须逐行累加 CellHeight(row)。
 * 直排是另一套坐标（列沿 x、字沿 y），另写一路。
 * 坐标约定：x/y 相对正文列原点（光栅图左上角），调用方须先减
 * ReadContentArea() 原点与列内偏移 col_x。
 */

struct SelectionHit {
    bool found = false;
    size_t item_index = 0;
    size_t byte_offset = 0;  // item.text 内的字节偏移，不含行尾显示连字符
    BookSourcePosition source;
};

/** @brief 触控点反推行与字元；插图带、空白行、行外一律不命中 */
SelectionHit SelectionHitTest(const Page& page, const lv_font_t* font, int spacing_percent, lv_coord_t para_gap,
                              int page_w, int page_h, const TextStyle& style, int x, int y, bool vertical,
                              bool rtl);

/**
 * @brief R7：長按專用吸附命中——段距帶（行／欄之間空隙）長按吸附最近
 * 行／欄，不再掉回翻頁（Abel 未定案段距帶 A/B/C，UX review 建議 B，
 * Abel 定案全做）。僅供長按入口；點按（翻頁／點畫線）維持精確命中。
 * 距最近行太遠（頁尾大片空白）不吸附，維持不命中。
 */
SelectionHit SelectionHitTestSnap(const Page& page, const lv_font_t* font, int spacing_percent,
                                  lv_coord_t para_gap, int page_w, int page_h, const TextStyle& style, int x,
                                  int y, bool vertical, bool rtl);

/** @brief 选区：源区间半开 [start, end) 加摘录文字 */
struct SelectionRange {
    BookSourcePosition start, end;
    std::string text;
};

/**
 * @brief S14：一格「上一步」快照（Abel 定案 B：取消維持一次離開，
 * 動作列另加〔復原〕鈕）。
 *
 * 選取範圍每次變更（擴句／擴段、點按移端點）前保留前一狀態；
 * 按〔復原〕退回上一步。只存一格：復原後清除，不可連續復原到
 * 更早；變更結果與原範圍相同（擴選達界無變化、點按落在原端點）
 * 不覆寫快照，否則復原會退回同一個範圍、把真正的上一步吃掉。
 * 生命週期由呼叫端管理：進選取模式與 S4 問 AI 恢復選取時重置，
 * 取消／完成畫線／離開閱讀（BookSelectionExit）清除。
 */
struct SelectionUndoSnapshot {
    bool valid = false;
    SelectionRange range;
};

/** @brief 兩選區源範圍是否相同（摘錄文字不比，範圍同即文字同） */
bool SelectionRangesEqual(const SelectionRange& a, const SelectionRange& b);

/**
 * @brief S14：範圍變更前存快照。next 與 current 相同或 current
 * 無效時不覆寫、回 false；否則快照＝current、回 true。
 */
bool SelectionUndoCapture(SelectionUndoSnapshot& snapshot, const SelectionRange& current,
                          const SelectionRange& next);

/** @brief S14：是否有可復原的上一步（〔復原〕鈕可用狀態） */
bool SelectionUndoAvailable(const SelectionUndoSnapshot& snapshot);

/**
 * @brief S14：復原上一步——range 換成快照並清除快照，回 true；
 * 無快照不動 range、回 false（不可連續復原）。
 */
bool SelectionUndoApply(SelectionUndoSnapshot& snapshot, SelectionRange& range);

/** @brief S14：清除快照（進選取／恢復選取／離開選取時重置） */
void SelectionUndoReset(SelectionUndoSnapshot& snapshot);

/** @brief 长按选中单位：中文单字，英文连续字母串为一词 */
SelectionRange SelectionExpandWord(const Page& page, const SelectionHit& hit);

/** @brief 扩到句：句界 。！？；……，含其后的引号收尾 */
SelectionRange SelectionExpandSentence(const Page& page, const SelectionRange& current);

/** @brief 扩到段：以 para_gap_before / 章名 / 换行为界 */
SelectionRange SelectionExpandParagraph(const Page& page, const SelectionRange& current);

/** @brief 取源区间对应的文字（跨行／跨块拼接，供端点移动后重取摘录） */
std::string SelectionTextForRange(const Page& page, const BookSourcePosition& start, const BookSourcePosition& end);

/**
 * @brief R1＋S1：選區內點按應移起點（true）或終點（false）。
 *
 * 命中在選區外時移外側端點；區內比「字元序號距離」：全頁文字攤平
 * 後，命中序號距選區起／終序號（終為半開，一 past 最後一字）較近
 * 者被移，等距移起點。不可只比 PageItem（行）距離——同行選區兩端
 * 行距皆 0，舊判斷永遠移起點，點右半想縮尾端反而起點跳走（S1）；
 * 跨行等行距時同理以字元序號決勝。序號每次由來源位置即時重算，
 * 不用快取序號（擴句／擴段後快取過期會誤移，R1）。直排攤平序即
 * 欄內閱讀序，同一判斷適用（點欄下半移終點、上半移起點）。
 */
bool SelectionTapMovesStart(const Page& page, const SelectionRange& range, const SelectionHit& hit);

/**
 * @brief R8＋S3：選區終點的下緣 y（相對正文列原點），未知回 -1。
 *
 * 用實際座標重放版面推進：橫排看終點所在行的下緣 y；直排看終點
 * 字元在欄內的下緣 y。不可用 item 序號比例代替——橫排短頁（章末
 * 只有幾行）比例會把上方選取誤判為底部；直排 item 序是欄位進度
 * （左右軸），與字元 y 無關，比例判斷在直排兩方向都會反。
 * 座標相對正文列原點，與 SelectionHitTest 同一約定。
 */
int SelectionEndBottomY(const Page& page, const lv_font_t* font, int spacing_percent, lv_coord_t para_gap,
                        int page_w, int page_h, const TextStyle& style, const BookSourcePosition& range_end,
                        bool vertical);

/**
 * @brief S3：動作列是否在頂部（遲滯帶，純函式）。
 *
 * 終點下緣進入下 1/4（> 3/4 page_h）才移頂；已在頂部時，終點回到
 * 上 1/2（<= 1/2 page_h）才回底；中間帶（1/2, 3/4] 維持目前位置，
 * 擴段／微調跨界線不再逐次上下翻跳、按鈕不換位。進入選取模式時
 * 呼叫端把 currently_at_top 重置為 false（動作列建置在底部），首次
 * 判斷即依當下位置決定：終點在下 1/4 直接移頂，中間帶留底（底列
 * 不遮中間帶終點）。end_bottom 未知（<0）或 page_h 無效時維持現況。
 */
bool SelectionBarAtTop(int end_bottom, int page_h, bool currently_at_top);

/**
 * @brief S4：問 AI 期間暫存的選取恢復階段。
 *
 * kInAsk＝已從選取模式進問 AI（文字面板開著，或語音會話進行中），
 * 尚未決定回書方式；kAwaitingResume＝語音路徑已明確啟動回書
 * （關覆蓋頁／返回鍵），等閱讀器重開完成（ResumeReader 依 .pos
 * 重建畫面）後才恢復。編輯器入口與整頁問不暫存，維持 kNone。
 */
enum class SelectionRestorePhase : uint8_t { kNone, kInAsk, kAwaitingResume };

/** @brief S4：觸發恢復判定的時機（與階段必須配對，見 SelectionRestoreEligible） */
enum class SelectionRestoreTrigger : uint8_t { kAskPanelClosed, kBookReopened };

/**
 * @brief S4：暫存選取此刻是否可恢復（純函式）。
 *
 * 階段與觸發必須配對：文字問答關面板只恢復 kInAsk；書重開完成只
 * 恢復 kAwaitingResume（語音回書）。kInAsk 遇書重開＝使用者中途
 * 離開語音（回首頁後另開書），不恢復、由呼叫端丟棄暫存，避免隔了
 * 一段時間重開同書同頁選取突然冒出來。頁面已變（翻頁／換書／
 * 重排後頁碼不同）一律不恢復，避免錯位選區；選取已在進行中、
 * 範圍無效、閱讀畫面未就緒（工作階段未開／非閱讀狀態／圖文頁）
 * 亦不恢復。
 */
bool SelectionRestoreEligible(SelectionRestorePhase phase, SelectionRestoreTrigger trigger, bool same_book,
                              bool same_page, bool range_valid, bool reader_ready, bool selection_active);

/** @brief 取某 PageItem 与某源区间的相交字节段（供光栅画底线） */
bool SelectionItemByteSpan(const PageItem& item, const BookSourceRange& range, size_t& out_begin, size_t& out_end);
