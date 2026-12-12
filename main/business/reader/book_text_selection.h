#pragma once

#include <cstddef>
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

/** @brief 长按选中单位：中文单字，英文连续字母串为一词 */
SelectionRange SelectionExpandWord(const Page& page, const SelectionHit& hit);

/** @brief 扩到句：句界 。！？；……，含其后的引号收尾 */
SelectionRange SelectionExpandSentence(const Page& page, const SelectionRange& current);

/** @brief 扩到段：以 para_gap_before / 章名 / 换行为界 */
SelectionRange SelectionExpandParagraph(const Page& page, const SelectionRange& current);

/** @brief 取源区间对应的文字（跨行／跨块拼接，供端点移动后重取摘录） */
std::string SelectionTextForRange(const Page& page, const BookSourcePosition& start, const BookSourcePosition& end);

/**
 * @brief R1：選區內點按應移起點（true）或終點（false）。
 *
 * 端點所在 PageItem 序號每次由選區來源位置即時重算，不用快取序號：
 * 擴句／擴段改變選區後快取序號過期，區內判定會誤移端點（且 size_t
 * 相減下溢）。命中在選區外時移外側端點，區內移序號較近一端。
 */
bool SelectionTapMovesStart(const Page& page, const SelectionRange& range, const SelectionHit& hit);

/**
 * @brief R8：選區終點是否落在畫面下三分之一（動作列移頂判斷）。
 *
 * 用實際座標重放版面推進：橫排看終點所在行的下緣 y；直排看終點
 * 字元在欄內的下緣 y。不可用 item 序號比例代替——橫排短頁（章末
 * 只有幾行）比例會把上方選取誤判為底部；直排 item 序是欄位進度
 * （左右軸），與字元 y 無關，比例判斷在直排兩方向都會反。
 * 座標相對正文列原點，與 SelectionHitTest 同一約定。
 */
bool SelectionEndInBottomThird(const Page& page, const lv_font_t* font, int spacing_percent,
                               lv_coord_t para_gap, int page_w, int page_h, const TextStyle& style,
                               const BookSourcePosition& range_end, bool vertical);

/** @brief 取某 PageItem 与某源区间的相交字节段（供光栅画底线） */
bool SelectionItemByteSpan(const PageItem& item, const BookSourceRange& range, size_t& out_begin, size_t& out_end);
