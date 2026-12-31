// assistant_paginate.cc — split from assistant_screen.cc
#include <algorithm>
#include <string_view>
#include <esp_log.h>
#include "ui/apps/assistant/assistant_paginate.h"
#include "ui/apps/assistant/assistant_screen_priv.h"
#include "business/conversation/chat_cloud.h"
#include "business/reader/text_encoding.h"
#include "business/reader/text_spacing.h"
#include "ui/common/drawing/a2ui/a2ui.h"
#include "ui/common/drawing/a2ui/a2ui_math.h"
#include "ui/common/drawing/ui_layout.h"

static constexpr int kCardInset = A2UI_CARD_PADDING + A2UI_CARD_BORDER;

static lv_coord_t ViewportWidth() {
    const auto width = Assistant_State().layout.viewport_w;
    return width > 0 ? width : LV_HOR_RES - 2 * ScreenPageInset(kContentPadX);
}

static bool HasVisibleText(std::string_view text) {
    for (size_t i = 0; i < text.size();) {
        uint32_t cp = 0;
        const size_t n = Utf8Next(reinterpret_cast<const uint8_t*>(text.data()) + i, text.size() - i, &cp);
        if (!n) {
            break;
        }
        if (cp > 0x20 && cp != 0xA0 && cp != 0x3000) {
            return true;
        }
        i += n;
    }
    return false;
}

static bool HasPageContent(const FlowList& page) {
    for (const auto& item : page) {
        switch (item.kind) {
            case FlowKind::MsgGap:
            case FlowKind::Spacer:
            case FlowKind::Divider:
            case FlowKind::CardBegin:
            case FlowKind::CardEnd:
                break;
            case FlowKind::Text:
            case FlowKind::Math:
            case FlowKind::Header:
            case FlowKind::ListItem:
            case FlowKind::Badge:
            case FlowKind::Status:
                if (HasVisibleText(item.text) || HasVisibleText(item.text2)) {
                    return true;
                }
                break;
            case FlowKind::RichText:
                for (const auto& span : item.spans) {
                    if (HasVisibleText(span.text)) {
                        return true;
                    }
                }
                break;
            default:
                return true;
        }
    }
    return false;
}

struct AssistantTextLine {
    size_t begin;
    size_t end;
    bool hyphen;
    bool justify;
};

struct AssistantPaginateYunxinPaginationCache {
    bool valid = false;
    size_t flow_index = 0;
    const lv_font_t* font = nullptr;
    lv_coord_t width = 0, height = 0, letter_space = 0, line_height = 0;
    ChatString text;
    ChatVector<AssistantTextLine> ranges;
    size_t page = 0, page_first_line = 0, page_flow_begin = 0;
    lv_coord_t page_text_y = 0;
    FlowList page_prefix;
} yunxin_cache;

static void TrimTrailingLines(std::string_view text, ChatVector<AssistantTextLine>& lines) {
    while (!lines.empty()) {
        const auto& line = lines.back();
        if (HasVisibleText(text.substr(line.begin, line.end - line.begin))) {
            break;
        }
        lines.pop_back();
    }
}

// 云信增量缓存保留原文偏移，仅重算旧末行及其后的内容。
static void WrapPlainText(std::string_view text, const lv_font_t* font, int gap, int available,
                          ChatVector<AssistantTextLine>& lines, size_t begin = 0) {
    int width = 0;
    for (size_t i = begin; i < text.size();) {
        if (text[i] == '\n') {
            lines.push_back({begin, i, false, false});
            ++i;
            begin = i;
            width = 0;
            continue;
        }
        uint32_t cp = 0;
        const auto n = Utf8Next(reinterpret_cast<const uint8_t*>(text.data()) + i, text.size() - i, &cp);
        const int advance = Assistant_GlyphWidth(font, cp);
        if (i > begin && width + gap + advance > available) {
            lines.push_back({begin, i, false, false});
            begin = i;
            width = 0;
        }
        width += advance + (i > begin ? gap : 0);
        i += n;
    }
    if (begin < text.size()) {
        lines.push_back({begin, text.size(), false, false});
    }
    TrimTrailingLines(text, lines);
}

// 用源字节偏移匹配字体，分页与绘制均按每个片段的实际字形测量。
struct AssistantSpanCursor {
    const FlowItem& item;
    size_t span = 0;
    size_t end = 0;

    bool BoldAt(size_t offset) {
        if (item.kind == FlowKind::Text) {
            return item.bold;
        }
        while (offset >= end && span < item.spans.size()) {
            end += item.spans[span].text.size();
            ++span;
        }
        return span && item.spans[span - 1].bold;
    }
};

static ChatVector<AssistantTextLine> BreakTextLines(const FlowItem& item, std::string_view text, int available) {
    ChatVector<AssistantTextLine> lines;
    const int gap = a2ui_variant_letter_space(item.variant.c_str());
    AssistantSpanCursor fonts{item};
    size_t begin = 0;
    size_t english_end = 0;
    while (begin < text.size()) {
        VerticalBreakState breaks;
        TextSpacingState spacing;
        int width = 0;
        size_t split = 0;
        size_t word_end = begin;
        size_t i = begin;
        auto cursor = fonts;
        for (; i < text.size() && text[i] != '\n';) {
            if (split && i == split) {
                break;
            }
            uint32_t cp = 0;
            const size_t n = Utf8Next(reinterpret_cast<const uint8_t*>(text.data()) + i, text.size() - i, &cp);
            const auto* font = Assistant_FontFor(cursor.BoldAt(i));
            if (i >= word_end && ReaderEnglishLetter(cp)) {
                // 超长单词跨行时沿用词尾，避免每行重新扫描剩余正文。
                if (i >= english_end) {
                    english_end = i + 1;
                    while (english_end < text.size()) {
                        const char c = text[english_end];
                        if (!ReaderEnglishLetter(c) && !(c == '\'' && english_end + 1 < text.size() &&
                                                        ReaderEnglishLetter(text[english_end + 1]))) {
                            break;
                        }
                        ++english_end;
                    }
                }
                word_end = english_end;
                auto word = cursor;
                size_t at = i;
                const auto plan = ReaderPlanEnglishBreak(
                    text.substr(i, word_end - i), available - width, word_end - i + 1, i == begin,
                    [&](uint32_t c) {
                        if (c == '-') {
                            return Assistant_GlyphWidth(font, c) + gap;
                        }
                        return Assistant_GlyphWidth(Assistant_FontFor(word.BoldAt(at++)), c) + gap;
                    }, true);
                if (plan.move_word && VerticalCanBreak(breaks.previous, cp)) {
                    break;
                }
                split = plan.hyphen ? i + plan.prefix : 0;
            }
            lv_font_glyph_dsc_t glyph{};
            const bool known = lv_font_get_glyph_dsc(font, &glyph, cp, 0);
            ObserveTextGlyph(spacing, font, cp, glyph, known, gap);
            width += TextAdvanceWithGap(TextGlyphAdvance(glyph), gap);
            breaks.Observe(cp, i, i, true);
            if (i > begin && width > available && !CanFitTrailingPunctuation(cp, width, available, spacing)) {
                if (breaks.valid) {
                    i = breaks.text_size;
                }
                break;
            }
            i += n;
        }
        size_t end = i;
        while (end > begin && text[end - 1] == ' ') {
            --end;
        }
        while (i < text.size() && text[i] == ' ') {
            ++i;
        }
        const bool paragraph = i == text.size() || text[i] == '\n';
        lines.push_back({begin, end, split != 0 && end == split, !paragraph});
        begin = i + (i < text.size() && text[i] == '\n' ? 1 : 0);
        fonts.BoldAt(begin);
    }
    TrimTrailingLines(text, lines);
    return lines;
}

static void AppendTextLine(SpirVec<SpanRun>& out, AssistantSpanCursor& cursor, std::string_view text,
                           const AssistantTextLine& line) {
    size_t pos = line.begin;
    do {
        const bool bold = cursor.BoldAt(pos);
        const size_t end = cursor.item.kind == FlowKind::Text ? line.end : std::min(line.end, cursor.end);
        auto& run = out.emplace_back();
        run.bold = bold;
        run.text.assign(text.data() + pos, end - pos);
        pos = end;
    } while (pos < line.end);
    auto& tail = out.back();
    if (line.hyphen) {
        tail.text.push_back('-');
    }
    tail.line_end = true;
    tail.justify = line.justify;
}

// 按字节范围切片 RichText spans（UTF-8 字节偏移）。
SpirVec<SpanRun> SliceSpans(const SpirVec<SpanRun>& spans, size_t byte_begin, size_t byte_end) {
    SpirVec<SpanRun> out;
    size_t off = 0;
    for (const auto& sp : spans) {
        const size_t sp_begin = off;
        const size_t sp_end = off + sp.text.size();
        off = sp_end;
        if (sp_end <= byte_begin || sp_begin >= byte_end) {
            continue;
        }
        const size_t a = byte_begin > sp_begin ? byte_begin - sp_begin : 0;
        const size_t b = byte_end < sp_end ? byte_end - sp_begin : sp.text.size();
        if (a >= b) {
            continue;
        }
        SpanRun cut;
        cut.bold = sp.bold;
        cut.text = sp.text.substr(a, b - a);
        out.push_back(std::move(cut));
    }
    return out;
}

ChatString SpansConcat(const SpirVec<SpanRun>& spans) {
    ChatString s;
    for (const auto& sp : spans) {
        s.append(sp.text.data(), sp.text.size());
    }
    return s;
}

static lv_coord_t EstimateItemHeight(const FlowItem& item, lv_coord_t viewport_w, lv_coord_t viewport_h) {
    const lv_coord_t line_h = Assistant_FontLineHeight(Assistant_UiFont());
    switch (item.kind) {
        case FlowKind::Divider:
            return kDividerH;
        case FlowKind::Spacer:
            return item.spacer_h > 0 ? item.spacer_h : kDefaultSpacerH;
        case FlowKind::Button:
            return kButtonH;
        case FlowKind::Badge:
            return line_h + kBadgeExtra;
        case FlowKind::Progress:
            return line_h + kProgressExtra + 18;
        case FlowKind::Status:
            return line_h;
        case FlowKind::Header: {
            lv_coord_t h = line_h + kHeaderExtra;
            if (!item.text2.empty()) {
                h += line_h + kHeaderSubGap;
            }
            return h;
        }
        case FlowKind::ListItem: {
            lv_coord_t h = line_h + kListItemExtra;
            if (!item.text2.empty()) {
                h += line_h + kHeaderSubGap;
            }
            return h;
        }
        case FlowKind::MsgGap:
        case FlowKind::Image:
        case FlowKind::CardBegin:
        case FlowKind::CardEnd:
        case FlowKind::Text:
        case FlowKind::RichText:
            return 0;  // 由 AppendOneFlowItem 单独处理
        case FlowKind::Math: {
            int32_t h = a2ui_math_measure_height(item.text.c_str(), item.math_display, viewport_w);
            if (h < line_h) {
                h = line_h * 2;
            }
            if (h > viewport_h) {
                h = viewport_h;
            }
            return static_cast<lv_coord_t>(h);
        }
    }
    return line_h;
}

bool IsTextLike(FlowKind k) {
    return k == FlowKind::Text || k == FlowKind::RichText;
}

void ReopenCards(FlowList& cur, int card_depth, lv_coord_t& y) {
    for (int i = 0; i < card_depth; ++i) {
        FlowItem begin;
        begin.kind = FlowKind::CardBegin;
        cur.push_back(std::move(begin));
        y += kCardInset;
    }
}

void NotePageContent(size_t fi) {
    if (Assistant_State().layout.open_page_flow_begin == static_cast<size_t>(-1)) {
        Assistant_State().layout.open_page_flow_begin = fi;
    }
}

void CommitPage(FlowList& cur) {
    if (!HasPageContent(cur)) {
        cur.clear();
        Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
        return;
    }
    const size_t begin = Assistant_State().layout.open_page_flow_begin == static_cast<size_t>(-1)
                             ? Assistant_State().layout.building_flow_fi
                             : Assistant_State().layout.open_page_flow_begin;
    Assistant_State().layout.pages.push_back(std::move(cur));
    Assistant_State().layout.page_flow_begin.push_back(begin);
    Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
    cur.clear();
}

void PushPage(FlowList& cur, int card_depth, lv_coord_t& y) {
    if (cur.empty()) {
        return;
    }
    CommitPage(cur);
    y = 0;
    ReopenCards(cur, card_depth, y);
}

int CardDepthBefore(size_t fi) {
    int d = 0;
    for (size_t i = 0; i < fi && i < Assistant_State().layout.flow.size(); ++i) {
        if (Assistant_State().layout.flow[i].kind == FlowKind::CardBegin) {
            ++d;
        } else if (Assistant_State().layout.flow[i].kind == FlowKind::CardEnd && d > 0) {
            --d;
        }
    }
    return d;
}

// 把可折行文本块按行装进页面，保证不半行截断。first_page_out：本项首次入页的页码。
static void PaginateTextLike(const FlowItem& item, FlowList& cur, lv_coord_t& y, lv_coord_t viewport_w,
                             lv_coord_t viewport_h, int card_depth, int* first_page_out) {
    const lv_coord_t line_h = Assistant_FontLineHeight(Assistant_UiFont());
    // 云信语音缓存按原文前缀增量更新，保留既有的逐字折行。
    const bool use_reader = item.wrap && !ChatCloudIsYunxin();
    const bool rich = item.kind == FlowKind::RichText;
    ChatString full = rich ? SpansConcat(item.spans) : ChatString{};
    const std::string_view text = rich ? std::string_view(full) : std::string_view(item.text);
    ChatVector<AssistantTextLine> rows;
    if (use_reader) {
        const int available = std::max<int>(1, viewport_w - 2 * card_depth * kCardInset);
        rows = BreakTextLines(item, text, available);
    } else {
        WrapPlainText(text, Assistant_FontFor(!rich && item.bold), a2ui_variant_letter_space(item.variant.c_str()),
                      viewport_w, rows);
    }
    const size_t count = rows.size();
    AssistantSpanCursor cursor{item};
    const bool cache_yunxin = !use_reader && card_depth == 0 && rich && item.spans.size() == 2 &&
                              item.spans[0].text == "AI：" &&
                              item.spans[1].text == Assistant_State().stream.yunxin_formatter.Text().c_str() &&
                              !Assistant_State().stream.yunxin_text.empty() &&
                              Assistant_State().layout.building_flow_fi + 1 == Assistant_State().layout.flow.size();
    if (cache_yunxin) {
        yunxin_cache.valid = true;
        yunxin_cache.flow_index = Assistant_State().layout.building_flow_fi;
        yunxin_cache.font = Assistant_UiFont();
        yunxin_cache.width = viewport_w;
        yunxin_cache.height = viewport_h;
        yunxin_cache.letter_space = a2ui_variant_letter_space(item.variant.c_str());
        yunxin_cache.line_height = line_h;
        yunxin_cache.text = std::move(full);
        yunxin_cache.ranges = rows;
    }
    size_t i = 0;
    while (i < count) {
        if (y + line_h > viewport_h && !cur.empty()) {
            PushPage(cur, card_depth, y);
        }
        if (cache_yunxin) {
            yunxin_cache.page = Assistant_State().layout.pages.size();
            yunxin_cache.page_first_line = i;
            yunxin_cache.page_prefix = cur;
            yunxin_cache.page_text_y = y;
            yunxin_cache.page_flow_begin = Assistant_State().layout.open_page_flow_begin;
            if (yunxin_cache.page_flow_begin == static_cast<size_t>(-1)) {
                yunxin_cache.page_flow_begin = yunxin_cache.flow_index;
            }
        }
        size_t take = 0;
        lv_coord_t used = 0;
        while (i + take < count) {
            if (y + used + line_h > viewport_h) {
                break;
            }
            used += line_h;
            ++take;
        }
        if (take == 0) {
            take = 1;
            used = line_h;
        }

        FlowItem slice;
        slice.kind = use_reader ? FlowKind::RichText : item.kind;
        slice.variant = item.variant;
        slice.bold = item.bold;
        slice.wrap = item.wrap;
        if (use_reader) {
            for (size_t j = i; j < i + take; ++j) {
                AppendTextLine(slice.spans, cursor, text, rows[j]);
            }
        } else if (rich) {
            slice.spans = SliceSpans(item.spans, rows[i].begin, rows[i + take - 1].end);
        } else {
            for (size_t j = i; j < i + take; ++j) {
                if (j != i) {
                    slice.text.push_back('\n');
                }
                slice.text.append(text.data() + rows[j].begin, rows[j].end - rows[j].begin);
            }
        }
        cur.push_back(std::move(slice));
        NotePageContent(Assistant_State().layout.building_flow_fi);
        if (first_page_out != nullptr && *first_page_out < 0) {
            *first_page_out = static_cast<int>(Assistant_State().layout.pages.size());
        }
        y += used;
        i += take;
        if (i < count) {
            PushPage(cur, card_depth, y);
        }
    }
}

// 拆出循环体：避免 xtensa-gcc 在 Assistant_RebuildPages 的 lambda+CFG 上 ICE（fwprop1/try_forward_edges）
void EnsureRoom(FlowList& cur, lv_coord_t& y, int card_depth, lv_coord_t vh, lv_coord_t need) {
    if (y + need > vh && !cur.empty()) {
        PushPage(cur, card_depth, y);
    }
}

void MarkFlowFirstPage(size_t fi) {
    NotePageContent(fi);
    if (fi < Assistant_State().layout.flow_first_page.size() && Assistant_State().layout.flow_first_page[fi] < 0) {
        Assistant_State().layout.flow_first_page[fi] = static_cast<int>(Assistant_State().layout.pages.size());
    }
}

void AppendOneFlowItem(size_t fi, FlowList& cur, lv_coord_t& y, int& card_depth, lv_coord_t vw, lv_coord_t vh) {
    Assistant_State().layout.building_flow_fi = fi;
    const auto& item = Assistant_State().layout.flow[fi];
    if (item.kind == FlowKind::MsgGap) {
        if (!cur.empty()) {
            y += kBlockGap;
        }
        return;
    }
    if (item.kind == FlowKind::CardBegin) {
        EnsureRoom(cur, y, card_depth, vh, kCardInset + Assistant_FontLineHeight(Assistant_UiFont()));
        MarkFlowFirstPage(fi);
        cur.push_back(item);
        ++card_depth;
        y += kCardInset;
        return;
    }
    if (item.kind == FlowKind::CardEnd) {
        MarkFlowFirstPage(fi);
        cur.push_back(item);
        if (card_depth > 0) {
            --card_depth;
        }
        y += kCardInset;
        return;
    }
    if (IsTextLike(item.kind)) {
        PaginateTextLike(item, cur, y, vw, vh, card_depth, &Assistant_State().layout.flow_first_page[fi]);
        if (!cur.empty()) {
            y += kBlockGap;
        }
        return;
    }

    if (item.kind == FlowKind::Image) {
        // 只修改分页副本，重新排版仍以消息声明的原始尺寸为准。
        const int inset = card_depth * kCardInset;
        const UiSize source{item.img_w > 0 ? item.img_w : kDefaultImgW, item.img_h > 0 ? item.img_h : kDefaultImgH};
        const UiSize available{std::max<int>(1, vw - 2 * inset), std::max<int>(1, vh - 2 * inset)};
        const UiSize box = UiLayoutFitImage(available, source, false);
        const int height = item.text.empty() ? box.height
                                             : std::max<int>(box.height, Assistant_FontLineHeight(Assistant_UiFont()));
        EnsureRoom(cur, y, card_depth, vh - inset, height);
        MarkFlowFirstPage(fi);
        auto& image = cur.emplace_back(item);
        image.img_w = box.width;
        image.img_h = box.height;
        y += height + kBlockGap;
        return;
    }
    const lv_coord_t h = EstimateItemHeight(item, vw, vh);
    EnsureRoom(cur, y, card_depth, vh, h);
    if (h > vh && !cur.empty()) {
        PushPage(cur, card_depth, y);
    }
    MarkFlowFirstPage(fi);
    cur.push_back(item);
    y += h + kBlockGap;
}

int Assistant_RebuildPagesTail() try {
    Assistant_ResetYunxinPagination();
    if (Assistant_State().layout.pages.empty() ||
        Assistant_State().layout.page_flow_begin.size() != Assistant_State().layout.pages.size()) {
        Assistant_RebuildPages();
        return 0;
    }
    size_t fi0 = Assistant_State().layout.page_flow_begin.back();
    if (fi0 >= Assistant_State().layout.flow.size()) {
        Assistant_RebuildPages();
        return 0;
    }
    int page0 = static_cast<int>(Assistant_State().layout.pages.size()) - 1;
    // 末页若是长文续页，须退回到该 flow 项首次入页处再排；退到的页仍以续页开头时继续回退
    while (fi0 < Assistant_State().layout.flow_first_page.size() && Assistant_State().layout.flow_first_page[fi0] >= 0 &&
        Assistant_State().layout.flow_first_page[fi0] < page0) {
        page0 = Assistant_State().layout.flow_first_page[fi0];
        fi0 = Assistant_State().layout.page_flow_begin[static_cast<size_t>(page0)];
    }
    if (page0 < 0 || static_cast<size_t>(page0) > Assistant_State().layout.pages.size() ||
        fi0 >= Assistant_State().layout.flow.size()) {
        Assistant_RebuildPages();
        return 0;
    }

    Assistant_State().layout.pages.resize(static_cast<size_t>(page0));
    Assistant_State().layout.page_flow_begin.resize(static_cast<size_t>(page0));
    Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);

    if (Assistant_State().layout.flow_first_page.size() < Assistant_State().layout.flow.size()) {
        Assistant_State().layout.flow_first_page.resize(Assistant_State().layout.flow.size(), -1);
    }
    for (size_t i = 0; i < Assistant_State().layout.flow_first_page.size(); ++i) {
        if (i >= fi0 || Assistant_State().layout.flow_first_page[i] >= page0) {
            Assistant_State().layout.flow_first_page[i] = -1;
        }
    }

    const lv_coord_t vw = ViewportWidth();
    const lv_coord_t vh = Assistant_State().layout.viewport_h > 0
                              ? Assistant_State().layout.viewport_h
                              : (LV_VER_RES - kFooterH - kPageIndicatorH - kContentPadY * 2);

    FlowList cur;
    lv_coord_t y = 0;
    int card_depth = CardDepthBefore(fi0);
    if (card_depth > 0) {
        ReopenCards(cur, card_depth, y);
    }
    for (size_t fi = fi0; fi < Assistant_State().layout.flow.size(); ++fi) {
        AppendOneFlowItem(fi, cur, y, card_depth, vw, vh);
    }
    CommitPage(cur);
    if (Assistant_State().layout.pages.empty()) {
        Assistant_State().layout.pages.push_back({});
        Assistant_State().layout.page_flow_begin.push_back(0);
        page0 = 0;
    }
    Assistant_ClampPageIndex();
    ESP_LOGD(TAG, "paginated tail flow=%u page=%d -> %u pages (flow=%u)", static_cast<unsigned>(fi0), page0,
             static_cast<unsigned>(Assistant_State().layout.pages.size()),
             static_cast<unsigned>(Assistant_State().layout.flow.size()));
    return page0;
} catch (const std::bad_alloc&) {
    Assistant_RebuildPages();
    return 0;
}

int Assistant_RebuildYunxinTextTail() try {
    auto& st = Assistant_State();
    auto& cache = yunxin_cache;
    const lv_coord_t vw = ViewportWidth();
    const lv_coord_t vh =
        st.layout.viewport_h > 0 ? st.layout.viewport_h : (LV_VER_RES - kFooterH - kPageIndicatorH - kContentPadY * 2);
    if (!cache.valid || st.layout.flow.empty() || cache.flow_index + 1 != st.layout.flow.size() ||
        cache.font != Assistant_UiFont() || cache.width != vw || cache.height != vh ||
        cache.line_height != Assistant_FontLineHeight(Assistant_UiFont()) || cache.page + 1 != st.layout.pages.size() ||
        st.layout.page_flow_begin.size() != st.layout.pages.size() || cache.ranges.empty()) {
        Assistant_RebuildPages();
        return 0;
    }
    const auto& item = st.layout.flow.back();
    ChatString full = SpansConcat(item.spans);
    if (item.kind != FlowKind::RichText || item.spans.size() != 2 || item.spans[0].text != "AI：" ||
        cache.letter_space != a2ui_variant_letter_space(item.variant.c_str()) || full.size() < cache.text.size() ||
        full.compare(0, cache.text.size(), cache.text) != 0) {
        Assistant_RebuildPages();
        return 0;
    }
    // Only the final physical line can change on append. Previous glyph widths
    // and UTF-8 line/page boundaries stay valid.
    const size_t restart = cache.ranges.back().begin;
    cache.ranges.pop_back();
    WrapPlainText(full, cache.font, cache.letter_space, vw, cache.ranges, restart);
    cache.text = std::move(full);

    // Retain completed pages verbatim; rebuild only the old final page and any
    // newly added pages, including any earlier messages sharing that final page.
    const int reflow_page = static_cast<int>(cache.page);
    st.layout.pages.resize(cache.page);
    st.layout.page_flow_begin.resize(cache.page);
    st.layout.building_flow_fi = cache.flow_index;
    st.layout.open_page_flow_begin = cache.page_flow_begin;
    FlowList cur = cache.page_prefix;
    lv_coord_t y = cache.page_text_y;
    size_t i = cache.page_first_line;
    while (i < cache.ranges.size()) {
        if (y + cache.line_height > vh && !cur.empty()) {
            PushPage(cur, 0, y);
        }
        cache.page = st.layout.pages.size();
        cache.page_first_line = i;
        cache.page_prefix = cur;
        cache.page_text_y = y;
        cache.page_flow_begin = st.layout.open_page_flow_begin;
        if (cache.page_flow_begin == static_cast<size_t>(-1)) {
            cache.page_flow_begin = cache.flow_index;
        }
        size_t take = 0;
        lv_coord_t used = 0;
        while (i + take < cache.ranges.size() && y + used + cache.line_height <= vh) {
            used += cache.line_height;
            ++take;
        }
        if (take == 0) {
            take = 1;
            used = cache.line_height;
        }
        FlowItem slice = item;
        slice.spans = SliceSpans(item.spans, cache.ranges[i].begin, cache.ranges[i + take - 1].end);
        slice.text.clear();
        cur.push_back(std::move(slice));
        NotePageContent(cache.flow_index);
        y += used;
        i += take;
        if (i < cache.ranges.size()) {
            PushPage(cur, 0, y);
        }
    }
    CommitPage(cur);
    Assistant_ClampPageIndex();
    return reflow_page;
} catch (const std::bad_alloc&) {
    Assistant_RebuildPages();
    return 0;
}

void Assistant_ResetYunxinPagination() {
    yunxin_cache = AssistantPaginateYunxinPaginationCache{};
}

void Assistant_ClampPageIndex() {
    if (Assistant_State().layout.page_index >= static_cast<int>(Assistant_State().layout.pages.size())) {
        Assistant_State().layout.page_index = static_cast<int>(Assistant_State().layout.pages.size()) - 1;
    }
    if (Assistant_State().layout.page_index < 0) {
        Assistant_State().layout.page_index = 0;
    }
}

void Assistant_RebuildPages() try {
    Assistant_ResetYunxinPagination();
    Assistant_State().layout.pages.clear();
    Assistant_State().layout.page_flow_begin.clear();
    Assistant_State().layout.open_page_flow_begin = static_cast<size_t>(-1);
    Assistant_State().layout.flow_first_page.assign(Assistant_State().layout.flow.size(), -1);
    const lv_coord_t vw = ViewportWidth();
    const lv_coord_t vh = Assistant_State().layout.viewport_h > 0
                              ? Assistant_State().layout.viewport_h
                              : (LV_VER_RES - kFooterH - kPageIndicatorH - kContentPadY * 2);

    FlowList cur;
    lv_coord_t y = 0;
    int card_depth = 0;
    for (size_t fi = 0; fi < Assistant_State().layout.flow.size(); ++fi) {
        AppendOneFlowItem(fi, cur, y, card_depth, vw, vh);
    }
    CommitPage(cur);
    if (Assistant_State().layout.pages.empty()) {
        Assistant_State().layout.pages.push_back({});
        Assistant_State().layout.page_flow_begin.push_back(0);
    }
    Assistant_ClampPageIndex();
    ESP_LOGD(TAG, "paginated %u pages (flow=%u, vw=%d vh=%d)",
             static_cast<unsigned>(Assistant_State().layout.pages.size()),
             static_cast<unsigned>(Assistant_State().layout.flow.size()), static_cast<int>(vw), static_cast<int>(vh));
} catch (const std::bad_alloc&) {
    Assistant_ResetYunxinPagination();
    Assistant_State().layout.pages.clear();
    Assistant_State().layout.page_flow_begin.clear();
    ESP_LOGW(TAG, "Pagination deferred: PSRAM exhausted");
}
