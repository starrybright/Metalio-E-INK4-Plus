/**
 * @file page_text_raster.cc
 * @brief 阅读正文页预渲 L8，供单张 lv_image 走 PARTIAL 上屏（避免逐字 I1 blend）
 */
#include <algorithm>
#include <cstring>
#include <string>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include "page_text_raster.h"
#include "book_text_selection.h"
#include "infra/diagnostics/firmware_memory.h"
#include "reader_page_render.h"
#include "text_encoding.h"
#include "vertical_text.h"

static constexpr int kGlyphScratch = 96;

/** @brief 单行内选区字节段与输出的字元格跨度（供光栅画底线） */
struct RasterSelSpan {
    size_t begin = SIZE_MAX, end = SIZE_MAX;
    int* out_x0 = nullptr;  // 横排：字元格 x 跨度
    int* out_x1 = nullptr;
    int* out_y0 = nullptr;  // 竖排：字元格 y 跨度
    int* out_y1 = nullptr;
};

/** @brief 取某 PageItem 与全部源区间的并集字节段 */
static bool UnionItemSpan(const PageItem& item, const BookSourceRange* ranges, size_t range_count, size_t& out_begin,
                          size_t& out_end) {
    bool any = false;
    size_t begin = SIZE_MAX, end = 0;
    for (size_t i = 0; i < range_count; ++i) {
        size_t span_begin = 0, span_end = 0;
        if (SelectionItemByteSpan(item, ranges[i], span_begin, span_end)) {
            any = true;
            begin = std::min(begin, span_begin);
            end = std::max(end, span_end);
        }
    }
    if (!any) {
        return false;
    }
    out_begin = begin;
    out_end = end;
    return true;
}

static bool RasterCancelled(const std::atomic<bool>* cancelled) {
    return cancelled && cancelled->load(std::memory_order_relaxed);
}

static uint8_t* GlyphScratch() {
    static uint8_t* s = nullptr;
    if (s == nullptr) {
        s = static_cast<uint8_t*>(
            heap_caps_malloc(static_cast<size_t>(kGlyphScratch) * kGlyphScratch, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (s == nullptr) {
            std::lock_guard<std::mutex> lock(firmware_internal_budget_mutex);
            if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >=
                size_t(kGlyphScratch) * kGlyphScratch) {
                s = static_cast<uint8_t*>(
                    heap_caps_malloc(size_t(kGlyphScratch) * kGlyphScratch, MALLOC_CAP_8BIT));
            }
        }
    }
    return s;
}

static void PlotInk(RasterImage& img, int x, int y) {
    if (x < 0 || y < 0 || x >= static_cast<int>(img.width) || y >= static_cast<int>(img.height)) {
        return;
    }
    img.pixels[static_cast<size_t>(y) * img.width + static_cast<size_t>(x)] = 0x00;
}

static void BlitGlyphA8(RasterImage& img, int dst_x, int dst_y, const uint8_t* a8, uint16_t box_w, uint16_t box_h,
                        uint32_t stride, bool antialias, bool rotate = false, int rotated_height = 0) {
    const int output_w = rotate && rotated_height > 0 ? rotated_height : box_w;
    for (uint16_t gy = 0; gy < box_h; ++gy) {
        const uint8_t* row = a8 + static_cast<size_t>(gy) * stride;
        for (int gx = 0; gx < output_w; ++gx) {
            const uint8_t coverage = row[rotate && rotated_height > 0 ? gx * box_w / output_w : gx];
            // Preserve coverage in the actual pre-rasterized reading path.
            if (coverage != 0) {
                const int x = dst_x + (rotate ? box_h - 1 - gy : gx);
                const int y = dst_y + (rotate ? gx : gy);
                if (x < 0 || y < 0 || x >= img.width || y >= img.height) {
                    continue;
                }
                auto& pixel = img.pixels[static_cast<size_t>(y) * img.width + x];
                pixel = antialias ? (unsigned(pixel) * (255 - coverage) + 127) / 255 : 0;
            }
        }
    }
}

// 字形重叠合成后统一加深灰边；整块黑白像素无需重写。
static bool FinishTextRaster(RasterImage& image, bool antialias, int strength,
                             const std::atomic<bool>* cancelled) {
    if (antialias) {
        for (int y = 0; y < image.height; ++y) {
            if (RasterCancelled(cancelled)) {
                image.Reset();
                return false;
            }
            size_t offset = static_cast<size_t>(y) * image.width;
            const size_t end = offset + image.width;
            for (; offset + sizeof(uint32_t) <= end; offset += sizeof(uint32_t)) {
                uint32_t pixels;
                std::memcpy(&pixels, image.pixels.data() + offset, sizeof(pixels));
                // 每字节内相邻位均相同，表示四个像素各自为纯黑或纯白。
                if (((pixels ^ (pixels >> 1)) & 0x7f7f7f7fu) == 0) {
                    continue;
                }
                for (unsigned byte = 0; byte < sizeof(pixels); ++byte) {
                    auto& pixel = image.pixels[offset + byte];
                    if (pixel != 0 && pixel != 255) {
                        pixel -= pixel * (2 - std::clamp(strength, 0, 2)) * 2 / 5;
                    }
                }
            }
            for (; offset < end; ++offset) {
                auto& pixel = image.pixels[offset];
                if (pixel != 0 && pixel != 255) {
                    pixel -= pixel * (2 - std::clamp(strength, 0, 2)) * 2 / 5;
                }
            }
        }
    }
    if (RasterCancelled(cancelled)) {
        image.Reset();
        return false;
    }
    image.BindDsc();
    return true;
}

static void DrawUnderline(RasterImage& img, int x0, int x1, int y, int mode) {
    if (mode <= 0 || x1 < x0) {
        return;
    }
    for (int dy = 0; dy < kReaderUnderlineThickness; ++dy) {
        const int py = y + dy;
        for (int x = x0; x <= x1; ++x) {
            if (mode == 2 && !ReaderDashedUnderlineInk(x - x0, dy)) {
                continue;
            }
            PlotInk(img, x, py);
        }
    }
}

static bool DrawUtf8Line(RasterImage& img, const lv_font_t* font, int x, int line_top, const char* utf8, bool faux_bold,
                         int* out_end_x, bool vertical, bool antialias, int* out_ink_bottom,
                         const TextLineSpacing& spacing, int letter_gap,
                         const std::atomic<bool>* cancelled, const RasterSelSpan* sel = nullptr) {
    if (font == nullptr || utf8 == nullptr) {
        return false;
    }
    if (sel != nullptr) {
        if (sel->out_x0 != nullptr) {
            *sel->out_x0 = INT32_MAX;
        }
        if (sel->out_x1 != nullptr) {
            *sel->out_x1 = INT32_MIN;
        }
        if (sel->out_y0 != nullptr) {
            *sel->out_y0 = INT32_MAX;
        }
        if (sel->out_y1 != nullptr) {
            *sel->out_y1 = INT32_MIN;
        }
    }
    uint8_t* scratch = GlyphScratch();
    if (scratch == nullptr) {
        return false;
    }
    lv_draw_buf_t draw_buf;
    lv_draw_buf_init(&draw_buf, kGlyphScratch, kGlyphScratch, LV_COLOR_FORMAT_A8, kGlyphScratch, scratch,
                     static_cast<size_t>(kGlyphScratch) * kGlyphScratch);

    const uint8_t* p = reinterpret_cast<const uint8_t*>(utf8);
    size_t left = std::strlen(utf8);
    int pen_x = x;
    int ink_bottom = -1;

    int glyph_index = 0;
    TextSpacingState spacing_state;
    size_t consumed = 0;
    while (left > 0) {
        if (RasterCancelled(cancelled)) {
            return false;
        }
        uint32_t cp = 0;
        const size_t n = Utf8Next(p, left, &cp);
        if (n == 0) {
            break;
        }
        p += n;
        left -= n;
        const size_t glyph_byte = consumed;
        consumed += n;
        if (cp == '\n' || cp == '\r') {
            if (vertical && cp == '\n') {
                pen_x += font->line_height;
            }
            continue;
        }

        const int vertical_slot = glyph_index++;
        const uint32_t glyph_cp = vertical ? VerticalGlyph(cp) : cp;
        lv_font_glyph_dsc_t gdsc{};
        if (!lv_font_get_glyph_dsc(font, &gdsc, glyph_cp, 0)) {
            if (!vertical) {
                ObserveTextGlyph(spacing_state, font, cp, gdsc, false, letter_gap);
            }
            const int glyph_advance =
                TextAdvanceWithGap(vertical ? VerticalAdvance(cp, font->line_height, 1)
                                            : std::max(1, static_cast<int>(lv_font_get_glyph_width(font, cp, 0))),
                                   letter_gap);
            if (sel != nullptr && glyph_byte < sel->end && glyph_byte + n > sel->begin) {
                const int cell0 = vertical ? line_top + pen_x - x : pen_x;
                if (!vertical && sel->out_x0 != nullptr && sel->out_x1 != nullptr) {
                    *sel->out_x0 = std::min(*sel->out_x0, cell0);
                    *sel->out_x1 = std::max(*sel->out_x1, cell0 + glyph_advance - 1);
                }
                if (vertical && sel->out_y0 != nullptr && sel->out_y1 != nullptr) {
                    *sel->out_y0 = std::min(*sel->out_y0, cell0);
                    *sel->out_y1 = std::max(*sel->out_y1, cell0 + glyph_advance - 1);
                }
            }
            pen_x += glyph_advance;
            continue;
        }
        if (!vertical) {
            ObserveTextGlyph(spacing_state, font, cp, gdsc, true, letter_gap);
        }
        const int shift =
            vertical ? spacing.Offset(vertical_slot) : spacing.Offset(spacing_state.slots, spacing_state.capacity);
        const int glyph_advance = TextAdvanceWithGap(
            vertical ? VerticalAdvance(cp, font->line_height, std::max(1, static_cast<int>(gdsc.adv_w)))
                     : TextGlyphAdvance(gdsc),
            letter_gap);
        const int sel_cell0 = vertical ? line_top + pen_x - x + shift : pen_x + shift;
        if (gdsc.resolved_font == nullptr) {
            gdsc.resolved_font = font;
        }
        // Use glyph-sized geometry for both built-in and external font callbacks.
        const uint32_t glyph_stride = lv_draw_buf_width_to_stride(gdsc.box_w, LV_COLOR_FORMAT_A8);
        if (static_cast<size_t>(glyph_stride) * gdsc.box_h > draw_buf.data_size) {
            return false;
        }
        draw_buf.header.w = gdsc.box_w;
        draw_buf.header.h = gdsc.box_h;
        draw_buf.header.stride = glyph_stride;
        draw_buf.header.cf = LV_COLOR_FORMAT_A8;
        const void* bm = lv_font_get_glyph_bitmap(&gdsc, &draw_buf);
        if (bm != nullptr && gdsc.box_w > 0 && gdsc.box_h > 0) {
            if (!vertical) {
                ink_bottom = std::max(ink_bottom, ReaderGlyphInkBottom(font, gdsc));
            }
            const auto* db = static_cast<const lv_draw_buf_t*>(bm);
            const uint8_t* a8 =
                (db != nullptr && db->data != nullptr) ? static_cast<const uint8_t*>(db->data) : scratch;
            // Font callbacks may reshape the output buffer (including built-in fonts).
            const uint32_t stride = db->header.stride;
            const bool rotate = vertical && VerticalRotate(glyph_cp);
            // 破折号沿列填满字格，保证相邻两段连接，复用原字形的线宽与覆盖度。
            const int rotated_height = vertical && cp == 0x2014 ? font->line_height : 0;
            const int box_w = rotate ? gdsc.box_h : gdsc.box_w;
            const int box_h = rotated_height > 0 ? rotated_height : rotate ? gdsc.box_w : gdsc.box_h;
            int gx = vertical ? x + (font->line_height - box_w) / 2 : pen_x + shift + gdsc.ofs_x;
            // 与 lv_draw_label：y1 = line_top + (lh - base) - box_h - ofs_y
            int gy = vertical ? line_top + pen_x - x + shift + (font->line_height - box_h) / 2
                              : line_top + static_cast<int>(font->line_height - font->base_line) -
                                    static_cast<int>(gdsc.box_h) - gdsc.ofs_y;
            if (vertical) {
                const int cell = font->line_height;
                const int top = line_top + pen_x - x + shift;
                switch (cp) {
                    case ',':
                    case '.':
                    case 0xFF0C:
                    case 0x3001:
                    case 0x3002:
                        gx = x + cell - box_w;
                        gy = top;
                        break;
                    case ':':
                    case ';':
                    case '!':
                    case '?':
                    case 0xFF1A:
                    case 0xFF1B:
                    case 0xFF01:
                    case 0xFF1F:
                        gx = x + cell - box_w;
                        break;
                    default:
                        break;
                }
            }
            BlitGlyphA8(img, gx, gy, a8, gdsc.box_w, gdsc.box_h, stride, antialias, rotate, rotated_height);
            if (faux_bold) {
                BlitGlyphA8(img, gx + 1, gy, a8, gdsc.box_w, gdsc.box_h, stride, antialias, rotate, rotated_height);
            }
            if (font->release_glyph != nullptr) {
                font->release_glyph(font, &gdsc);
            }
        }
        if (sel != nullptr && glyph_byte < sel->end && glyph_byte + n > sel->begin) {
            if (!vertical && sel->out_x0 != nullptr && sel->out_x1 != nullptr) {
                *sel->out_x0 = std::min(*sel->out_x0, sel_cell0);
                *sel->out_x1 = std::max(*sel->out_x1, sel_cell0 + glyph_advance - 1);
            }
            if (vertical && sel->out_y0 != nullptr && sel->out_y1 != nullptr) {
                *sel->out_y0 = std::min(*sel->out_y0, sel_cell0);
                *sel->out_y1 = std::max(*sel->out_y1, sel_cell0 + glyph_advance - 1);
            }
        }
        pen_x += glyph_advance;
    }
    if (out_end_x != nullptr) {
        *out_end_x = pen_x + (vertical ? spacing.Offset(std::max(0, glyph_index - 1))
                                       : spacing.Offset(spacing_state.slots, spacing_state.capacity) - spacing.trim);
    }
    if (out_ink_bottom != nullptr) {
        *out_ink_bottom = ink_bottom;
    }
    return true;
}

uint8_t ReadingBackgroundPixel(int mode, int x, int y, int width, int height) {
    constexpr int kReadingGridPitch = 24;  // 方格目标间距，单位像素
    constexpr int kReadingDotPitch = 32;   // 点阵目标间距，单位像素
    if (x < 0 || x >= width || y < 0 || y >= height) {
        return 255;
    }
    if (mode != 1 && mode != 2) {
        return 255;
    }
    const bool dots = mode == 2;
    const int size = dots ? 4 : 1;
    const int pitch = dots ? kReadingDotPitch : kReadingGridPitch;
    const int bottom = std::max(0, height - 2);
    if (!dots && y > bottom) {
        return 255;
    }
    const int span_x = std::max(1, width - size);
    const int span_y = std::max(1, dots ? height - size : bottom);
    const int shorter = std::min(span_x, span_y);
    const int cells = std::max(1, (shorter + pitch / 2) / pitch);
    const int columns = span_x <= span_y ? cells : (span_x * cells + shorter / 2) / shorter;
    const int rows = span_y <= span_x ? cells : (span_y * cells + shorter / 2) / shorter;
    const bool vertical = x * columns % span_x < columns * size;
    const bool horizontal = y * rows % span_y < rows * size;
    if (dots) {
        // 完整点阵均分整页；4×4 棋盘保留半墨覆盖率，维持二值快速刷新。
        return vertical && horizontal && (x + y) % 2 == 0 ? 0 : 255;
    }
    const bool corner = (x == 0 || x == width - 1) && (y == 0 || y == bottom);
    return ((vertical && y % 3 == 0) || (horizontal && x % 3 == 0) || corner) ? 0 : 255;
}

bool RasterPageTextToL8(const Page& page, const lv_font_t* font, int spacing_percent, lv_coord_t para_gap, int page_w,
                        int page_h, int underline_mode, RasterImage& out, bool antialias, std::vector<int>* image_tops,
                        const TextStyle& style, const BookSourceRange* ranges, size_t range_count,
                        const std::atomic<bool>* cancelled) {
    out.Reset();
    if (image_tops) {
        image_tops->clear();
    }
    if (font == nullptr || page_w <= 0 || page_h <= 0) {
        return false;
    }
    const auto layout = MakeTextLineLayout(font, page_h, spacing_percent, false, style.line_gap);
    const int image_h = EstimatePageTextHeight(page, font, spacing_percent, para_gap, page_h, style.line_gap);
    if (image_h <= 0) {
        return false;
    }
    const size_t n = static_cast<size_t>(page_w) * static_cast<size_t>(image_h);
    FirmwareMemoryDemand demand(n + size_t(kGlyphScratch) * kGlyphScratch);
    if (!FirmwarePsramCanAllocate(n)) {
        ESP_LOGW("TextRaster", "operation=raster result=memory_reserve");
        return false;
    }
    try {
        out.pixels.assign(n, 0xFF);
    } catch (...) {
        out.Reset();
        return false;
    }
    out.width = static_cast<uint16_t>(page_w);
    out.height = static_cast<uint16_t>(image_h);

    const lv_coord_t indent_px = ParaIndentPadPx(font, style.indent_chars);
    lv_coord_t y = 0;
    int row = 0;
    bool any = false, previous_title = false;

    for (const auto& item : page.items) {
        if (RasterCancelled(cancelled)) {
            out.Reset();
            return false;
        }
        if (item.kind != ContentKind::kText) {
            if (image_tops) {
                image_tops->push_back(y);
            }
            y += item.image_h;
            previous_title = false;
            any = true;
            continue;
        }
        if (item.text.empty()) {
            continue;
        }
        if (item.para_gap_before && any) {
            y = static_cast<lv_coord_t>(y + ReaderParagraphGap(para_gap, previous_title));
        }
        if (row >= layout.count || y + layout.CellHeight(row) > page_h) {
            return false;
        }

        lv_coord_t text_x = 0;
        const char* txt = item.text.c_str();
        // 章名可能含「第N章\\n章节名」：按行画并垂直推进
        if (item.chapter_title && std::strchr(txt, '\n') != nullptr) {
            const char* p = txt;
            size_t line_off = 0;
            while (p != nullptr && *p != '\0') {
                const char* nl = std::strchr(p, '\n');
                std::string line = nl ? std::string(p, static_cast<size_t>(nl - p)) : std::string(p);
                const auto spacing = MakeTextLineSpacing(font, line, page_w, false, false, style.letter_gap);
                const lv_coord_t tw = spacing.width;
                text_x = tw < page_w ? static_cast<lv_coord_t>((page_w - tw) / 2) : 0;
                if (row >= layout.count || y + layout.CellHeight(row) > page_h) {
                    return false;
                }
                const int line_y = y + layout.TextOffset(row);
                int ink_bottom = -1, sel_x0 = 0, sel_x1 = -1;
                RasterSelSpan sel_span;
                size_t item_span_begin = 0, item_span_end = 0;
                if (UnionItemSpan(item, ranges, range_count, item_span_begin, item_span_end)) {
                    const size_t lo = std::max(item_span_begin, line_off);
                    const size_t hi = std::min(item_span_end, line_off + line.size());
                    if (lo < hi) {
                        sel_span.begin = lo - line_off;
                        sel_span.end = hi - line_off;
                        sel_span.out_x0 = &sel_x0;
                        sel_span.out_x1 = &sel_x1;
                    }
                }
                if (!DrawUtf8Line(out, font, text_x, line_y, line.c_str(), true, nullptr, false, antialias,
                                  &ink_bottom, spacing, style.letter_gap, cancelled, &sel_span)) {
                    out.Reset();
                    return false;
                }
                if (sel_x0 <= sel_x1 && ink_bottom >= 0) {
                    DrawUnderline(out, sel_x0, sel_x1,
                                  line_y + ReaderUnderlineTop(ink_bottom) + style.underline_offset, 1);
                }
                y += layout.CellHeight(row++);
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
        if (item.chapter_title || item.centered) {
            const lv_coord_t tw = spacing.width;
            text_x = tw < page_w ? static_cast<lv_coord_t>((page_w - tw) / 2) : 0;
        } else if (item.para_indent) {
            text_x = indent_px;
        }

        int end_x = text_x;
        int ink_bottom = -1;
        const int line_y = y + layout.TextOffset(row);
        int sel_x0 = 0, sel_x1 = -1;
        RasterSelSpan sel_span;
        size_t span_begin = 0, span_end = 0;
        if (UnionItemSpan(item, ranges, range_count, span_begin, span_end)) {
            sel_span.begin = span_begin;
            sel_span.end = span_end;
            sel_span.out_x0 = &sel_x0;
            sel_span.out_x1 = &sel_x1;
        }
        if (!DrawUtf8Line(out, font, text_x, line_y, txt, item.chapter_title, &end_x, false, antialias, &ink_bottom,
                          spacing, style.letter_gap, cancelled, &sel_span)) {
            out.Reset();
            return false;
        }
        if (!item.chapter_title && underline_mode > 0 && ink_bottom >= 0) {
            const int ul_y = line_y + ReaderUnderlineTop(ink_bottom) + style.underline_offset;
            DrawUnderline(out, text_x, end_x - 1, ul_y, underline_mode);
        }
        if (sel_x0 <= sel_x1 && ink_bottom >= 0) {
            const int ul_y = line_y + ReaderUnderlineTop(ink_bottom) + style.underline_offset;
            DrawUnderline(out, sel_x0, sel_x1, ul_y, 1);
        }
        y += layout.CellHeight(row++);
        any = true;
        previous_title = item.chapter_title;
    }

    return FinishTextRaster(out, antialias, style.aa_strength, cancelled) && any;
}

bool RasterPageVerticalTextToL8(const Page& page, const lv_font_t* font, int spacing_percent, lv_coord_t para_gap,
                                int page_w, int page_h, int rule_mode, RasterImage& out, bool antialias,
                                bool right_to_left, const TextStyle& style, const BookSourceRange* ranges,
                                size_t range_count, const std::atomic<bool>* cancelled) {
    out.Reset();
    if (!font || font->line_height == 0 || page_w <= 0 || page_h <= 0 || !PageIsTextOnly(page)) {
        return false;
    }
    FirmwareMemoryDemand demand(size_t(page_w) * page_h + size_t(kGlyphScratch) * kGlyphScratch);
    if (!FirmwarePsramCanAllocate(size_t(page_w) * page_h)) {
        ESP_LOGW("TextRaster", "operation=vertical_raster result=memory_reserve");
        return false;
    }
    try {
        out.pixels.assign(static_cast<size_t>(page_w) * page_h, 0xFF);
    } catch (...) {
        return false;
    }
    out.width = static_cast<uint16_t>(page_w);
    out.height = static_cast<uint16_t>(page_h);
    const int cell = font->line_height;
    const auto layout = MakeTextLineLayout(font, page_w, spacing_percent, true, style.line_gap);
    int x = 0, row = 0;
    bool any = false, previous_title = false;
    for (const auto& item : page.items) {
        if (RasterCancelled(cancelled)) {
            out.Reset();
            return false;
        }
        if (item.kind != ContentKind::kText || item.text.empty()) {
            continue;
        }
        if (any && item.para_gap_before) {
            x += ReaderParagraphGap(para_gap, previous_title);
        }
        if (row >= layout.count || x + layout.CellHeight(row) > page_w) {
            out.Reset();
            return false;
        }
        const int column_x = (right_to_left ? page_w - x - layout.CellHeight(row) : x) + layout.TextOffset(row);
        const int top = item.para_indent && !item.chapter_title
                            ? std::min(style.indent_chars * cell, std::max(0, page_h - cell))
                            : 0;
        const auto spacing = MakeTextLineSpacing(font, item.text, page_h - top,
                                                 style.justify && item.justify && !item.chapter_title,
                                                 true, style.letter_gap);
        int sel_y0 = 0, sel_y1 = -1;
        RasterSelSpan sel_span;
        size_t span_begin = 0, span_end = 0;
        if (UnionItemSpan(item, ranges, range_count, span_begin, span_end)) {
            sel_span.begin = span_begin;
            sel_span.end = span_end;
            sel_span.out_y0 = &sel_y0;
            sel_span.out_y1 = &sel_y1;
        }
        if (!DrawUtf8Line(out, font, column_x, top, item.text.c_str(), item.chapter_title, nullptr, true, antialias,
                          nullptr, spacing, style.letter_gap, cancelled, &sel_span)) {
            out.Reset();
            return false;
        }
        if (!item.chapter_title && rule_mode > 0) {
            const int rule_x =
                column_x + cell + kReaderUnderlineGap + style.underline_offset;
            for (int y = 0; y < page_h; ++y) {
                if (rule_mode != 2 || ReaderDashedUnderlineInk(y, 0)) {
                    PlotInk(out, rule_x, y);
                }
            }
        }
        if (sel_y0 <= sel_y1) {
            const int rule_x = column_x + cell + kReaderUnderlineGap + style.underline_offset;
            for (int y = sel_y0; y <= sel_y1; ++y) {
                PlotInk(out, rule_x, y);
            }
        }
        x += layout.CellHeight(row++);
        previous_title = item.chapter_title;
        any = true;
    }
    return FinishTextRaster(out, antialias, style.aa_strength, cancelled) && any;
}

int EstimatePageTextHeight(const Page& page, const lv_font_t* font, int spacing_percent, lv_coord_t para_gap, int max_h,
                           int line_gap) {
    if (!font || max_h <= 0) {
        return 0;
    }
    const auto layout = MakeTextLineLayout(font, max_h, spacing_percent, false, line_gap);
    if (layout.count <= 0) {
        return 0;
    }
    int row = 0, y = 0;
    bool any = false, previous_title = false;
    for (const auto& item : page.items) {
        if (item.kind != ContentKind::kText) {
            if (item.image_h <= 0 || item.image_h > max_h - y) {
                return 0;
            }
            y += item.image_h;
            previous_title = false;
            any = true;
            continue;
        }
        if (item.text.empty()) {
            continue;
        }
        if (item.para_gap_before && any) {
            y += ReaderParagraphGap(para_gap, previous_title);
        }
        int lines = 1;
        if (item.chapter_title) {
            for (size_t i = 0; i + 1 < item.text.size(); ++i) {
                if (item.text[i] == '\n') {
                    ++lines;
                }
            }
        }
        while (lines-- > 0) {
            if (row >= layout.count || y + layout.CellHeight(row) > max_h) {
                return 0;
            }
            y += layout.CellHeight(row++);
        }
        previous_title = item.chapter_title;
        any = true;
    }
    return any ? y : 0;
}

bool PageIsTextOnly(const Page& page) {
    for (const auto& item : page.items) {
        if (item.kind == ContentKind::kImage) {
            return false;
        }
    }
    return true;
}
