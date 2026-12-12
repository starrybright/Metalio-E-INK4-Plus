/**
 * @file book_text_selection.cc
 * @brief P2 精确选取：命中判定（重走光栅）与扩选（词／句／段）
 */
#include <algorithm>
#include <cstring>
#include <vector>
#include "book_text_selection.h"
#include "reader_page_render.h"
#include "text_encoding.h"
#include "text_spacing.h"
#include "vertical_text.h"

namespace {

size_t EffectiveTextLen(const PageItem& item) {
    if (item.text.empty()) {
        return 0;
    }
    return item.hyphenated ? item.text.size() - 1 : item.text.size();
}

bool IsWordChar(uint32_t cp) {
    return ReaderEnglishLetter(cp) || (cp >= '0' && cp <= '9');
}

bool IsSentenceTerminator(uint32_t cp) {
    switch (cp) {
        case 0x3002:  // 。
        case 0xFF01:  // ！
        case 0xFF1F:  // ？
        case 0xFF1B:  // ；
        case 0x2026:  // …
        case '.':
        case '!':
        case '?':
            return true;
        default:
            return false;
    }
}

bool IsClosingQuote(uint32_t cp) {
    switch (cp) {
        case 0x300D:  // 」
        case 0x300F:  // 』
        case 0x3011:  // 】
        case 0x301B:  // 〕
        case 0xFF09:  // ）
        case 0xFF3D:  // ］
        case 0xFF5D:  // ｝
        case 0x201D:  // ”
        case 0x2019:  // ’
        case ')':
        case ']':
        case '}':
        case '"':
        case '\'':
            return true;
        default:
            return false;
    }
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

/**
 * @brief 横排单行逐字重放：与 DrawUtf8Line 同一 slots/capacity 推进。
 * @return 命中时 true，out_byte 为该字元起始字节（过中线取下一字元边界）
 */
bool HitLineH(const lv_font_t* font, const std::string& text, size_t len, int x0, int tx,
              const TextLineSpacing& spacing, int letter_gap, size_t& out_byte) {
    if (font == nullptr || len == 0) {
        return false;
    }
    int pen_x = x0;
    TextSpacingState state;
    size_t i = 0;
    int best_dist = -1;
    size_t best_byte = 0;
    while (i < len) {
        uint32_t cp = 0;
        const size_t n = Utf8Next(reinterpret_cast<const uint8_t*>(text.data()) + i, len - i, &cp);
        if (n == 0) {
            break;
        }
        if (cp == '\n' || cp == '\r') {
            i += n;
            continue;
        }
        const size_t glyph_byte = i;
        lv_font_glyph_dsc_t gdsc{};
        const bool known = lv_font_get_glyph_dsc(font, &gdsc, cp, 0);
        int cell_left, advance;
        if (!known) {
            ObserveTextGlyph(state, font, cp, gdsc, false, letter_gap);
            advance = TextAdvanceWithGap(std::max(1, static_cast<int>(lv_font_get_glyph_width(font, cp, 0))),
                                         letter_gap);
            cell_left = pen_x;
        } else {
            ObserveTextGlyph(state, font, cp, gdsc, true, letter_gap);
            const int shift = spacing.Offset(state.slots, state.capacity);
            advance = TextAdvanceWithGap(TextGlyphAdvance(gdsc), letter_gap);
            cell_left = pen_x + shift;
        }
        const int cell_right = cell_left + advance;
        int dist = 0;
        size_t candidate = glyph_byte;
        if (tx < cell_left) {
            dist = cell_left - tx;
            candidate = glyph_byte;
        } else if (tx >= cell_right) {
            dist = tx - cell_right + 1;
            candidate = glyph_byte + n;
        } else if (tx - cell_left > advance / 2) {
            candidate = glyph_byte + n;
        }
        if (best_dist < 0 || dist < best_dist) {
            best_dist = dist;
            best_byte = candidate;
        }
        pen_x += advance;
        i += n;
    }
    if (best_dist < 0) {
        return false;
    }
    out_byte = std::min(best_byte, len);
    return true;
}

/** @brief 竖排单列逐字重放：与 DrawUtf8Line 竖排分支同一推进 */
bool HitLineV(const lv_font_t* font, const std::string& text, size_t len, int col_x, int top, int ty,
              const TextLineSpacing& spacing, int letter_gap, size_t& out_byte) {
    if (font == nullptr || len == 0) {
        return false;
    }
    int pen = col_x;
    int glyph_index = 0;
    size_t i = 0;
    int best_dist = -1;
    size_t best_byte = 0;
    while (i < len) {
        uint32_t cp = 0;
        const size_t n = Utf8Next(reinterpret_cast<const uint8_t*>(text.data()) + i, len - i, &cp);
        if (n == 0) {
            break;
        }
        if (cp == '\n') {
            pen += font->line_height;
            i += n;
            continue;
        }
        if (cp == '\r') {
            i += n;
            continue;
        }
        const size_t glyph_byte = i;
        const int slot = glyph_index++;
        lv_font_glyph_dsc_t gdsc{};
        const bool known = lv_font_get_glyph_dsc(font, &gdsc, cp, 0);
        int cell_top, advance;
        if (!known) {
            advance =
                TextAdvanceWithGap(VerticalAdvance(cp, font->line_height, 1), letter_gap);
            cell_top = top + (pen - col_x);
        } else {
            const int shift = spacing.Offset(slot);
            advance = TextAdvanceWithGap(
                VerticalAdvance(cp, font->line_height, std::max(1, static_cast<int>(gdsc.adv_w))), letter_gap);
            cell_top = top + (pen - col_x) + shift;
        }
        const int cell_bottom = cell_top + advance;
        int dist = 0;
        size_t candidate = glyph_byte;
        if (ty < cell_top) {
            dist = cell_top - ty;
            candidate = glyph_byte;
        } else if (ty >= cell_bottom) {
            dist = ty - cell_bottom + 1;
            candidate = glyph_byte + n;
        } else if (ty - cell_top > advance / 2) {
            candidate = glyph_byte + n;
        }
        if (best_dist < 0 || dist < best_dist) {
            best_dist = dist;
            best_byte = candidate;
        }
        pen += advance;
        i += n;
    }
    if (best_dist < 0) {
        return false;
    }
    out_byte = std::min(best_byte, len);
    return true;
}

SelectionHit MakeHit(const PageItem& item, size_t item_index, size_t byte_offset) {
    SelectionHit hit;
    hit.found = true;
    hit.item_index = item_index;
    hit.byte_offset = byte_offset;
    hit.source = {item.source_chapter, item.source_block, item.source_begin + static_cast<uint32_t>(byte_offset)};
    return hit;
}

struct FlatChar {
    uint32_t cp = 0;
    size_t item = 0;
    size_t byte_off = 0;
    size_t byte_len = 0;
    bool para_start = false;
};

/** @brief 全页文字摊平成码点列（跳过插图、换行与行尾显示连字符） */
std::vector<FlatChar> BuildFlat(const Page& page) {
    std::vector<FlatChar> flat;
    for (size_t idx = 0; idx < page.items.size(); ++idx) {
        const auto& item = page.items[idx];
        if (item.kind != ContentKind::kText || item.text.empty() || item.source_block == UINT32_MAX) {
            continue;
        }
        const size_t len = EffectiveTextLen(item);
        bool para_start = item.para_gap_before || item.chapter_title || flat.empty();
        size_t i = 0;
        while (i < len) {
            uint32_t cp = 0;
            const size_t n = Utf8Next(reinterpret_cast<const uint8_t*>(item.text.data()) + i, len - i, &cp);
            if (n == 0) {
                break;
            }
            if (cp == '\n') {
                para_start = true;
                i += n;
                continue;
            }
            if (cp == '\r') {
                i += n;
                continue;
            }
            flat.push_back(FlatChar{cp, idx, i, n, para_start});
            para_start = false;
            i += n;
        }
    }
    return flat;
}

BookSourcePosition FlatPos(const Page& page, const FlatChar& c) {
    const auto& item = page.items[c.item];
    return {item.source_chapter, item.source_block, item.source_begin + static_cast<uint32_t>(c.byte_off)};
}

SelectionRange FlatSlice(const Page& page, const std::vector<FlatChar>& flat, size_t begin, size_t end) {
    SelectionRange range;
    if (begin >= end || end > flat.size()) {
        return range;
    }
    range.start = FlatPos(page, flat[begin]);
    const auto& last = flat[end - 1];
    const auto& item = page.items[last.item];
    range.end = {item.source_chapter, item.source_block,
                 item.source_begin + static_cast<uint32_t>(last.byte_off + last.byte_len)};
    for (size_t i = begin; i < end; ++i) {
        // R18：跨段選取保留段落分隔（換行），摘錄與問 AI 文字不再段段黏連。
        if (i > begin && flat[i].para_start) {
            range.text.push_back('\n');
        }
        AppendUtf8(range.text, flat[i].cp);
    }
    return range;
}

/** @brief 在摊平列中找第一个源位置 >= pos 的字元 */
size_t FlatLowerBound(const Page& page, const std::vector<FlatChar>& flat, const BookSourcePosition& pos) {
    for (size_t i = 0; i < flat.size(); ++i) {
        if (!SourceBefore(FlatPos(page, flat[i]), pos)) {
            return i;
        }
    }
    return flat.size();
}

}  // namespace

SelectionHit SelectionHitTest(const Page& page, const lv_font_t* font, int spacing_percent, lv_coord_t para_gap,
                              int page_w, int page_h, const TextStyle& style, int x, int y, bool vertical,
                              bool rtl) {
    if (font == nullptr || page_w <= 0 || page_h <= 0) {
        return {};
    }
    if (vertical) {
        const int cell = font->line_height;
        const auto layout = MakeTextLineLayout(font, page_w, spacing_percent, true, style.line_gap);
        int col_x_origin = 0, row = 0;
        bool any = false, previous_title = false;
        for (size_t idx = 0; idx < page.items.size(); ++idx) {
            const auto& item = page.items[idx];
            if (item.kind != ContentKind::kText || item.text.empty()) {
                continue;
            }
            if (any && item.para_gap_before) {
                col_x_origin += ReaderParagraphGap(para_gap, previous_title);
            }
            if (row >= layout.count || col_x_origin + layout.CellHeight(row) > page_w) {
                return {};
            }
            const int cell_x =
                rtl ? page_w - col_x_origin - layout.CellHeight(row) : col_x_origin;
            // 直排 RTL 時列由右向左排，與光柵（page_text_raster.cc 直排分支）
            // 同一面鏡像公式；先前此處沿用 LTR 累計原點查 x，左側觸控會
            // 回到 item 0（章標題），右側／鏡像段距帶觸控則不命中、掉回翻頁。
            const int column_x = cell_x + layout.TextOffset(row);
            const int top = item.para_indent && !item.chapter_title
                                ? std::min(style.indent_chars * cell, std::max(0, page_h - cell))
                                : 0;
            if (x >= cell_x && x < cell_x + layout.CellHeight(row)) {
                const auto spacing = MakeTextLineSpacing(font, item.text, page_h - top,
                                                         style.justify && item.justify && !item.chapter_title, true,
                                                         style.letter_gap);
                size_t byte = 0;
                if (item.source_block != UINT32_MAX &&
                    HitLineV(font, item.text, EffectiveTextLen(item), column_x, top, y, spacing,
                             style.letter_gap, byte)) {
                    return MakeHit(item, idx, byte);
                }
                return {};
            }
            col_x_origin += layout.CellHeight(row++);
            previous_title = item.chapter_title;
            any = true;
        }
        return {};
    }

    const auto layout = MakeTextLineLayout(font, page_h, spacing_percent, false, style.line_gap);
    const lv_coord_t indent_px = ParaIndentPadPx(font, style.indent_chars);
    lv_coord_t row_y = 0;
    int row = 0;
    bool any = false, previous_title = false;
    for (size_t idx = 0; idx < page.items.size(); ++idx) {
        const auto& item = page.items[idx];
        if (item.kind != ContentKind::kText) {
            row_y += item.image_h;
            previous_title = false;
            any = true;
            continue;
        }
        if (item.text.empty()) {
            continue;
        }
        if (item.para_gap_before && any) {
            row_y = static_cast<lv_coord_t>(row_y + ReaderParagraphGap(para_gap, previous_title));
        }
        if (row >= layout.count || row_y + layout.CellHeight(row) > page_h) {
            return {};
        }
        const char* txt = item.text.c_str();
        if (item.chapter_title && std::strchr(txt, '\n') != nullptr) {
            const char* p = txt;
            size_t line_off = 0;
            while (p != nullptr && *p != '\0') {
                const char* nl = std::strchr(p, '\n');
                std::string line = nl ? std::string(p, static_cast<size_t>(nl - p)) : std::string(p);
                const auto spacing = MakeTextLineSpacing(font, line, page_w, false, false, style.letter_gap);
                const lv_coord_t tw = spacing.width;
                const lv_coord_t text_x = tw < page_w ? static_cast<lv_coord_t>((page_w - tw) / 2) : 0;
                if (row >= layout.count || row_y + layout.CellHeight(row) > page_h) {
                    return {};
                }
                if (y >= row_y && y < row_y + layout.CellHeight(row)) {
                    size_t byte = 0;
                    if (item.source_block != UINT32_MAX &&
                        HitLineH(font, line, line.size(), text_x, x, spacing, style.letter_gap, byte)) {
                        return MakeHit(item, idx, line_off + byte);
                    }
                    return {};
                }
                row_y += layout.CellHeight(row++);
                line_off += line.size() + (nl ? 1 : 0);
                p = nl ? nl + 1 : nullptr;
            }
            any = true;
            previous_title = true;
            continue;
        }
        const int available = page_w - (item.para_indent && !item.chapter_title ? indent_px : 0);
        const auto spacing = MakeTextLineSpacing(font, item.text, available,
                                                 style.justify && item.justify && !item.chapter_title, false,
                                                 style.letter_gap);
        lv_coord_t text_x = 0;
        if (item.chapter_title || item.centered) {
            const lv_coord_t tw = spacing.width;
            text_x = tw < page_w ? static_cast<lv_coord_t>((page_w - tw) / 2) : 0;
        } else if (item.para_indent) {
            text_x = indent_px;
        }
        if (y >= row_y && y < row_y + layout.CellHeight(row)) {
            size_t byte = 0;
            if (item.source_block != UINT32_MAX &&
                HitLineH(font, item.text, EffectiveTextLen(item), text_x, x, spacing, style.letter_gap, byte)) {
                return MakeHit(item, idx, byte);
            }
            return {};
        }
        row_y += layout.CellHeight(row++);
        any = true;
        previous_title = item.chapter_title;
    }
    return {};
}

SelectionRange SelectionExpandWord(const Page& page, const SelectionHit& hit) {
    SelectionRange empty;
    if (!hit.found || hit.item_index >= page.items.size()) {
        return empty;
    }
    const auto flat = BuildFlat(page);
    size_t idx = flat.size();
    for (size_t i = 0; i < flat.size(); ++i) {
        if (flat[i].item == hit.item_index && flat[i].byte_off >= hit.byte_offset) {
            idx = i;
            break;
        }
    }
    if (idx >= flat.size()) {
        return empty;
    }
    if (flat[idx].item != hit.item_index || flat[idx].byte_off != hit.byte_offset) {
        // 点在行尾边界：取同一行的最后一个字元
        if (idx == 0 || flat[idx - 1].item != hit.item_index) {
            return empty;
        }
        idx -= 1;
    }
    size_t begin = idx, end = idx + 1;
    if (IsWordChar(flat[idx].cp)) {
        while (begin > 0 && flat[begin - 1].item == flat[idx].item && IsWordChar(flat[begin - 1].cp)) {
            --begin;
        }
        // don't：撇号两侧皆字母时并入词内
        if (begin >= 2 && flat[begin - 1].cp == '\'' && ReaderEnglishLetter(flat[begin - 2].cp) &&
            flat[begin - 1].item == flat[idx].item && flat[begin - 2].item == flat[idx].item) {
            begin -= 2;
            while (begin > 0 && flat[begin - 1].item == flat[idx].item && IsWordChar(flat[begin - 1].cp)) {
                --begin;
            }
        }
        while (end < flat.size() && flat[end].item == flat[idx].item && IsWordChar(flat[end].cp)) {
            ++end;
        }
        if (end + 1 < flat.size() && flat[end].cp == '\'' && ReaderEnglishLetter(flat[end + 1].cp) &&
            flat[end].item == flat[idx].item && flat[end + 1].item == flat[idx].item) {
            end += 2;
            while (end < flat.size() && flat[end].item == flat[idx].item && IsWordChar(flat[end].cp)) {
                ++end;
            }
        }
    }
    return FlatSlice(page, flat, begin, end);
}

SelectionRange SelectionExpandSentence(const Page& page, const SelectionRange& current) {
    SelectionRange empty;
    if (!SourceBefore(current.start, current.end)) {
        return empty;
    }
    const auto flat = BuildFlat(page);
    size_t begin = FlatLowerBound(page, flat, current.start);
    size_t end = FlatLowerBound(page, flat, current.end);
    if (begin >= flat.size() || begin >= end) {
        return empty;
    }
    size_t s = begin;
    // 向左扫过收尾引号时先暂含；若其后再遇句界，引号属上一句，句首落在引号之后。
    size_t after_quotes = begin;
    bool in_quotes = false;
    while (s > 0) {
        if (flat[s].para_start) {
            break;
        }
        const uint32_t prev = flat[s - 1].cp;
        if (IsClosingQuote(prev)) {
            if (!in_quotes) {
                after_quotes = s;
                in_quotes = true;
            }
            --s;
            continue;
        }
        if (IsSentenceTerminator(prev)) {
            if (in_quotes) {
                s = after_quotes;
            }
            break;
        }
        --s;
    }
    size_t e = end;
    while (e < flat.size()) {
        if (flat[e].para_start) {
            break;
        }
        const uint32_t cp = flat[e].cp;
        if (IsSentenceTerminator(cp)) {
            ++e;
            while (e < flat.size() && IsClosingQuote(flat[e].cp)) {
                ++e;
            }
            break;
        }
        ++e;
    }
    return FlatSlice(page, flat, s, e);
}

SelectionRange SelectionExpandParagraph(const Page& page, const SelectionRange& current) {
    SelectionRange empty;
    if (!SourceBefore(current.start, current.end)) {
        return empty;
    }
    const auto flat = BuildFlat(page);
    size_t begin = FlatLowerBound(page, flat, current.start);
    size_t end = FlatLowerBound(page, flat, current.end);
    if (begin >= flat.size() || begin >= end) {
        return empty;
    }
    size_t s = begin;
    while (s > 0 && !flat[s].para_start) {
        --s;
    }
    size_t e = end;
    while (e < flat.size() && !flat[e].para_start) {
        ++e;
    }
    return FlatSlice(page, flat, s, e);
}

std::string SelectionTextForRange(const Page& page, const BookSourcePosition& start,
                                  const BookSourcePosition& end) {
    if (!SourceBefore(start, end)) {
        return {};
    }
    const auto flat = BuildFlat(page);
    const size_t begin = FlatLowerBound(page, flat, start);
    const size_t finish = FlatLowerBound(page, flat, end);
    if (begin >= flat.size() || begin >= finish) {
        return {};
    }
    return FlatSlice(page, flat, begin, finish).text;
}

bool SelectionTapMovesStart(const Page& page, const SelectionRange& range, const SelectionHit& hit) {
    if (!hit.found) {
        return true;
    }
    if (SourceBefore(hit.source, range.start)) {
        return true;
    }
    if (!SourceBefore(hit.source, range.end)) {
        return false;
    }
    // S1：區內比字元序號距離（攤平序），不比行距——同行兩端行距皆 0，
    // 舊判斷永遠移起點；跨行等行距也以字元序號決勝。命中序號落在
    // [start_idx, end_idx)（命中來源在選區內、終點半開），兩距皆非負；
    // 等距（正中間）移起點，規則固定可學。
    const auto flat = BuildFlat(page);
    const size_t start_idx = FlatLowerBound(page, flat, range.start);
    const size_t end_idx = FlatLowerBound(page, flat, range.end);
    const size_t hit_idx = FlatLowerBound(page, flat, hit.source);
    if (start_idx >= end_idx || hit_idx < start_idx || hit_idx >= end_idx) {
        return true;
    }
    return hit_idx - start_idx <= end_idx - hit_idx;
}

bool SelectionBarAtTop(int end_bottom, int page_h, bool currently_at_top) {
    if (end_bottom < 0 || page_h <= 0) {
        return currently_at_top;
    }
    if (currently_at_top) {
        // 已在頂：終點下緣回到上 1/2（含界線）才回底，中間帶維持頂部。
        return end_bottom * 2 > page_h;
    }
    // 在底：終點下緣進入下 1/4（嚴格大於 3/4）才移頂，中間帶維持底部。
    return end_bottom * 4 > page_h * 3;
}

bool SelectionRangesEqual(const SelectionRange& a, const SelectionRange& b) {
    return SourceEqual(a.start, b.start) && SourceEqual(a.end, b.end);
}

bool SelectionUndoCapture(SelectionUndoSnapshot& snapshot, const SelectionRange& current,
                          const SelectionRange& next) {
    // 無變化不覆寫：擴選達界、點按原端點都不是「上一步」，
    // 覆寫會讓復原退回同一範圍、真正的上一步遺失。
    if (!SourceBefore(current.start, current.end) || SelectionRangesEqual(current, next)) {
        return false;
    }
    snapshot.valid = true;
    snapshot.range = current;
    return true;
}

bool SelectionUndoAvailable(const SelectionUndoSnapshot& snapshot) {
    return snapshot.valid && SourceBefore(snapshot.range.start, snapshot.range.end);
}

bool SelectionUndoApply(SelectionUndoSnapshot& snapshot, SelectionRange& range) {
    if (!SelectionUndoAvailable(snapshot)) {
        SelectionUndoReset(snapshot);
        return false;
    }
    range = snapshot.range;
    SelectionUndoReset(snapshot);  // 只一格：復原後清除，不可連續復原
    return true;
}

void SelectionUndoReset(SelectionUndoSnapshot& snapshot) {
    snapshot = SelectionUndoSnapshot{};
}

bool SelectionRestoreEligible(SelectionRestorePhase phase, SelectionRestoreTrigger trigger, bool same_book,
                              bool same_page, bool range_valid, bool reader_ready, bool selection_active) {
    const bool phase_matches =
        (phase == SelectionRestorePhase::kInAsk && trigger == SelectionRestoreTrigger::kAskPanelClosed) ||
        (phase == SelectionRestorePhase::kAwaitingResume && trigger == SelectionRestoreTrigger::kBookReopened);
    return phase_matches && same_book && same_page && range_valid && reader_ready && !selection_active;
}

int SelectionEndBottomY(const Page& page, const lv_font_t* font, int spacing_percent, lv_coord_t para_gap,
                        int page_w, int page_h, const TextStyle& style, const BookSourcePosition& range_end,
                        bool vertical) {
    if (font == nullptr || page_w <= 0 || page_h <= 0) {
        return -1;
    }
    if (vertical) {
        // 終點 item：最後一個開始位置在終點之前的文字 item（與舊比例
        // 判斷的 end_item 同語意）；位置只看終點字元在欄內的 y。
        const PageItem* end_item = nullptr;
        for (const auto& item : page.items) {
            if (item.kind != ContentKind::kText || item.text.empty() || item.source_block == UINT32_MAX) {
                continue;
            }
            const BookSourcePosition begin{item.source_chapter, item.source_block, item.source_begin};
            if (SourceBefore(begin, range_end)) {
                end_item = &item;
            }
        }
        if (end_item == nullptr) {
            return -1;
        }
        const int cell = font->line_height;
        const int top = end_item->para_indent && !end_item->chapter_title
                            ? std::min(style.indent_chars * cell, std::max(0, page_h - cell))
                            : 0;
        const size_t len = EffectiveTextLen(*end_item);
        size_t end_byte = len;
        if (range_end.chapter == end_item->source_chapter && range_end.block == end_item->source_block &&
            range_end.offset > end_item->source_begin) {
            end_byte = std::min(end_byte, static_cast<size_t>(range_end.offset - end_item->source_begin));
        }
        // 重放 HitLineV 的字元推進（col_x 取 0，y 與欄位 x 無關），
        // 取終點前最後一個字元的下緣。
        const auto spacing = MakeTextLineSpacing(font, end_item->text, page_h - top,
                                                 style.justify && end_item->justify && !end_item->chapter_title,
                                                 true, style.letter_gap);
        int pen = 0, glyph_index = 0, bottom = top;
        size_t i = 0;
        while (i < len && i < end_byte) {
            uint32_t cp = 0;
            const size_t n = Utf8Next(reinterpret_cast<const uint8_t*>(end_item->text.data()) + i, len - i, &cp);
            if (n == 0) {
                break;
            }
            if (cp == '\n') {
                pen += cell;
                i += n;
                continue;
            }
            if (cp == '\r') {
                i += n;
                continue;
            }
            const int slot = glyph_index++;
            lv_font_glyph_dsc_t gdsc{};
            const bool known = lv_font_get_glyph_dsc(font, &gdsc, cp, 0);
            int cell_top, advance;
            if (!known) {
                advance = TextAdvanceWithGap(VerticalAdvance(cp, cell, 1), style.letter_gap);
                cell_top = top + pen;
            } else {
                advance = TextAdvanceWithGap(
                    VerticalAdvance(cp, cell, std::max(1, static_cast<int>(gdsc.adv_w))), style.letter_gap);
                cell_top = top + pen + spacing.Offset(slot);
            }
            bottom = cell_top + advance;
            pen += advance;
            i += n;
        }
        return bottom;
    }

    // 橫排：鏡像 SelectionHitTest 的行推進（含段距與章名多行），
    // 取終點所在行的下緣 y；短頁文字只佔上方時下緣自然在上半部。
    const auto layout = MakeTextLineLayout(font, page_h, spacing_percent, false, style.line_gap);
    lv_coord_t row_y = 0;
    int row = 0;
    bool any = false, previous_title = false;
    int end_bottom = -1;
    for (const auto& item : page.items) {
        if (item.kind != ContentKind::kText) {
            row_y += item.image_h;
            previous_title = false;
            any = true;
            continue;
        }
        if (item.text.empty()) {
            continue;
        }
        if (item.para_gap_before && any) {
            row_y = static_cast<lv_coord_t>(row_y + ReaderParagraphGap(para_gap, previous_title));
        }
        int lines = 1;
        if (item.chapter_title) {
            lines = 1 + static_cast<int>(std::count(item.text.begin(), item.text.end(), '\n'));
        }
        size_t line_off = 0;
        for (int line = 0; line < lines; ++line) {
            if (row >= layout.count || row_y + layout.CellHeight(row) > page_h) {
                return end_bottom;
            }
            if (item.source_block != UINT32_MAX) {
                const BookSourcePosition begin{item.source_chapter, item.source_block,
                                               item.source_begin + static_cast<uint32_t>(line_off)};
                if (SourceBefore(begin, range_end)) {
                    end_bottom = row_y + layout.CellHeight(row);
                }
            }
            row_y += layout.CellHeight(row++);
            if (line + 1 < lines) {
                const size_t nl = item.text.find('\n', line_off);
                line_off = nl == std::string::npos ? item.text.size() : nl + 1;
            }
        }
        any = true;
        previous_title = item.chapter_title;
    }
    return end_bottom;
}

bool SelectionItemByteSpan(const PageItem& item, const BookSourceRange& range, size_t& out_begin, size_t& out_end) {
    if (item.kind != ContentKind::kText || item.text.empty() || item.source_block == UINT32_MAX) {
        return false;
    }
    const BookSourcePosition item_begin{item.source_chapter, item.source_block, item.source_begin};
    const BookSourcePosition item_end{item.source_chapter, item.source_block, item.source_end};
    if (!SourceRangesOverlap(BookSourceRange{item_begin, item_end}, range)) {
        return false;
    }
    const size_t len = EffectiveTextLen(item);
    size_t begin = 0, end = len;
    if (range.start.chapter == item.source_chapter && range.start.block == item.source_block &&
        range.start.offset > item.source_begin) {
        begin = range.start.offset - item.source_begin;
    }
    if (range.end.chapter == item.source_chapter && range.end.block == item.source_block &&
        range.end.offset < item.source_end) {
        end = range.end.offset - item.source_begin;
    }
    begin = std::min(begin, len);
    end = std::min(end, len);
    if (begin >= end) {
        return false;
    }
    out_begin = begin;
    out_end = end;
    return true;
}

namespace {

struct SnapBand {
    int begin = 0, end = 0;  // [begin, end)
};

/** @brief 橫排各文字行 y 帶（鏡像 SelectionHitTest 橫排推進，含章名多行） */
std::vector<SnapBand> HorizontalBands(const Page& page, const lv_font_t* font, int spacing_percent,
                                      lv_coord_t para_gap, int page_h, const TextStyle& style) {
    std::vector<SnapBand> bands;
    const auto layout = MakeTextLineLayout(font, page_h, spacing_percent, false, style.line_gap);
    lv_coord_t row_y = 0;
    int row = 0;
    bool any = false, previous_title = false;
    for (const auto& item : page.items) {
        if (item.kind != ContentKind::kText) {
            row_y += item.image_h;
            previous_title = false;
            any = true;
            continue;
        }
        if (item.text.empty()) {
            continue;
        }
        if (item.para_gap_before && any) {
            row_y = static_cast<lv_coord_t>(row_y + ReaderParagraphGap(para_gap, previous_title));
        }
        int lines = 1;
        if (item.chapter_title) {
            lines = 1 + static_cast<int>(std::count(item.text.begin(), item.text.end(), '\n'));
        }
        for (int i = 0; i < lines; ++i) {
            if (row >= layout.count || row_y + layout.CellHeight(row) > page_h) {
                return bands;
            }
            bands.push_back(SnapBand{row_y, row_y + layout.CellHeight(row)});
            row_y += layout.CellHeight(row++);
        }
        any = true;
        previous_title = item.chapter_title;
    }
    return bands;
}

/** @brief 直排各文字欄 x 帶（鏡像 SelectionHitTest 直排推進與 RTL 鏡像） */
std::vector<SnapBand> VerticalBands(const Page& page, const lv_font_t* font, int spacing_percent,
                                    lv_coord_t para_gap, int page_w, const TextStyle& style, bool rtl) {
    std::vector<SnapBand> bands;
    const auto layout = MakeTextLineLayout(font, page_w, spacing_percent, true, style.line_gap);
    int col_x_origin = 0, row = 0;
    bool any = false, previous_title = false;
    for (const auto& item : page.items) {
        if (item.kind != ContentKind::kText || item.text.empty()) {
            continue;
        }
        if (any && item.para_gap_before) {
            col_x_origin += ReaderParagraphGap(para_gap, previous_title);
        }
        if (row >= layout.count || col_x_origin + layout.CellHeight(row) > page_w) {
            return bands;
        }
        const int cell_x = rtl ? page_w - col_x_origin - layout.CellHeight(row) : col_x_origin;
        bands.push_back(SnapBand{cell_x, cell_x + layout.CellHeight(row)});
        col_x_origin += layout.CellHeight(row++);
        any = true;
        previous_title = item.chapter_title;
    }
    return bands;
}

/** @brief 座標吸附到最近帶中心；已在帶內或距帶太遠回傳原值 */
int SnapToNearestBand(const std::vector<SnapBand>& bands, int pos, int max_distance) {
    int best_center = pos;
    int best_distance = -1;
    for (const auto& band : bands) {
        if (pos >= band.begin && pos < band.end) {
            return pos;
        }
        const int distance = pos < band.begin ? band.begin - pos : pos - band.end + 1;
        if (best_distance < 0 || distance < best_distance) {
            best_distance = distance;
            best_center = (band.begin + band.end) / 2;
        }
    }
    return best_distance >= 0 && best_distance <= max_distance ? best_center : pos;
}

}  // namespace

SelectionHit SelectionHitTestSnap(const Page& page, const lv_font_t* font, int spacing_percent,
                                  lv_coord_t para_gap, int page_w, int page_h, const TextStyle& style, int x,
                                  int y, bool vertical, bool rtl) {
    const SelectionHit direct =
        SelectionHitTest(page, font, spacing_percent, para_gap, page_w, page_h, style, x, y, vertical, rtl);
    if (direct.found || font == nullptr) {
        return direct;
    }
    // 吸附上限：段距（最大預設 80px 級）＋半行，頁尾大片空白不吸附。
    const int max_distance = static_cast<int>(para_gap) + font->line_height / 2;
    if (vertical) {
        const int snapped_x = SnapToNearestBand(
            VerticalBands(page, font, spacing_percent, para_gap, page_w, style, rtl), x, max_distance);
        if (snapped_x == x) {
            return direct;
        }
        return SelectionHitTest(page, font, spacing_percent, para_gap, page_w, page_h, style, snapped_x, y,
                                vertical, rtl);
    }
    const int snapped_y = SnapToNearestBand(
        HorizontalBands(page, font, spacing_percent, para_gap, page_h, style), y, max_distance);
    if (snapped_y == y) {
        return direct;
    }
    return SelectionHitTest(page, font, spacing_percent, para_gap, page_w, page_h, style, x, snapped_y, vertical,
                            rtl);
}
