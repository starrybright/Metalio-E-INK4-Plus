#include <cstring>
#include <cJSON.h>
#include <lvgl.h>
#include "business/reader/text_spacing.h"
#include "a2ui_internal.h"

static void DrawTextLine(lv_layer_t* layer, lv_draw_label_dsc_t& dsc, const lv_font_t* regular, const lv_font_t* bold,
                         const cJSON* first, const cJSON* next, const lv_area_t& area, int y, bool justify) {
    // 阅读器以字形边界计算可收紧的空白。混排行跨片段测量，再按同一组累计位移落笔。
    TextLineSpacing spacing;
    for (int pass = 0; pass < 2; ++pass) {
        TextSpacingState state;
        int width = 0;
        uint32_t cp = 0;
        for (const cJSON* span = first; span != next; span = span->next) {
            const char* text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(span, "text"));
            if (!text) {
                continue;
            }
            dsc.font = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(span, "bold")) ? bold : regular;
            const size_t len = std::strlen(text);
            for (size_t i = 0; i < len;) {
                i += Utf8Next(reinterpret_cast<const uint8_t*>(text) + i, len - i, &cp);
                lv_font_glyph_dsc_t glyph{};
                const bool known = lv_font_get_glyph_dsc(dsc.font, &glyph, cp, 0);
                ObserveTextGlyph(state, dsc.font, cp, glyph, known, dsc.letter_space);
                if (pass == 1) {
                    const lv_point_t point = {area.x1 + width + spacing.Offset(state.slots, state.capacity), y};
                    lv_draw_character(layer, &dsc, &point, cp);
                }
                width += TextAdvanceWithGap(TextGlyphAdvance(glyph), dsc.letter_space);
            }
        }
        if (pass == 0) {
            spacing = FinishTextLineSpacing(state, width, cp, lv_area_get_width(&area), justify);
        }
    }
}

void a2ui_draw_text_lines(lv_event_t* event) {
    auto* obj = static_cast<lv_obj_t*>(lv_event_get_target(event));
    auto* spans = static_cast<cJSON*>(lv_event_get_user_data(event));
    auto* layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_content_coords(obj, &area);
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    lv_obj_init_draw_label_dsc(obj, LV_PART_MAIN, &dsc);
    if (dsc.opa <= LV_OPA_MIN) {
        return;
    }
    const auto* regular = dsc.font;
    const auto* bold = lv_obj_get_style_text_font(obj, LV_PART_CUSTOM_FIRST);
    int y = area.y1;
    const cJSON* first = spans->child;
    for (const cJSON* span = first; span && y <= layer->_clip_area.y2; span = span->next) {
        const auto* justify = cJSON_GetObjectItemCaseSensitive(span, "lineJustify");
        if (!cJSON_IsBool(justify)) {
            continue;
        }
        if (y + regular->line_height > layer->_clip_area.y1) {
            DrawTextLine(layer, dsc, regular, bold, first, span->next, area, y, cJSON_IsTrue(justify));
        }
        first = span->next;
        y += regular->line_height;
    }
}
