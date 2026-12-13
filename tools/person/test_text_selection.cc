// Host tests for P2 text selection (word/sentence/paragraph expansion,
// item byte spans) and .bmk v2 (round-trip, v1 migration, checksum guard),
// plus P3 notes (AI note save, edit, clear-to-highlight, remove, caps).
// Build (upstream v2.0.90 removed the emulator LVGL/esp_compat copies;
// LVGL headers come from managed_components after a firmware build):
//   python3 tools/assets/gen_lang.py --source main/assets/lang_home.cc \
//       --output /tmp/p2test/lang_literals.h
//   g++ -std=c++17 -DEBOOK_EMULATOR -DLV_CONF_SKIP -I main -I /tmp/p2test \
//       -I managed_components/lvgl__lvgl -I managed_components/lvgl__lvgl/src \
//       -I tools/person/host_stubs -I tools/user_config/host_stubs \
//       tools/person/test_text_selection.cc \
//       main/business/reader/book_text_selection.cc \
//       main/business/reader/book_bookmarks.cc \
//       main/business/reader/text_encoding.cc \
//       tools/person/host_stubs/host_link_stubs.cc \
//       -o /tmp/test_text_selection
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "business/reader/book_text_selection.h"

extern "C" bool lv_font_get_glyph_dsc(const lv_font_t*, lv_font_glyph_dsc_t*, uint32_t, uint32_t) {
    return false;
}
extern "C" uint16_t lv_font_get_glyph_width(const lv_font_t*, uint32_t, uint32_t) {
    return 0;
}

static int g_pass = 0, g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

static PageItem MakeItem(const std::string& text, uint32_t block, uint32_t begin, bool para_gap = false,
                         bool hyphenated = false) {
    PageItem item;
    item.source_chapter = 0;
    item.source_block = block;
    item.source_begin = begin;
    item.source_end = begin + static_cast<uint32_t>(text.size() - (hyphenated ? 1 : 0));
    item.kind = ContentKind::kText;
    item.text = text;
    item.para_gap_before = para_gap;
    item.hyphenated = hyphenated;
    return item;
}

static SelectionHit HitAt(Page& page, size_t item, size_t byte_off) {
    SelectionHit hit;
    hit.found = true;
    hit.item_index = item;
    hit.byte_offset = byte_off;
    hit.source = {0, page.items[item].source_block,
                  page.items[item].source_begin + static_cast<uint32_t>(byte_off)};
    return hit;
}

// 直排光柵欄位（page_text_raster.cc 直排分支的同一走法）：回傳第 want 個
// 文字列在 page_w 內的 [lo, hi)；RTL 時列由右向左排，與命中判定無關的獨立對照。
static bool RenderedColumn(const Page& page, const lv_font_t* font, int page_w, int spacing_percent,
                           lv_coord_t para_gap, int line_gap, size_t want, bool rtl, int& lo, int& hi) {
    const auto layout = MakeTextLineLayout(font, page_w, spacing_percent, true, line_gap);
    int x = 0, row = 0;
    bool any = false, previous_title = false;
    for (size_t idx = 0; idx < page.items.size(); ++idx) {
        const auto& item = page.items[idx];
        if (item.kind != ContentKind::kText || item.text.empty()) {
            continue;
        }
        if (any && item.para_gap_before) {
            x += ReaderParagraphGap(para_gap, previous_title);
        }
        if (row >= layout.count) {
            return false;
        }
        const int cell = layout.CellHeight(row);
        if (idx == want) {
            lo = rtl ? page_w - x - cell : x;
            hi = lo + cell;
            return true;
        }
        x += cell;
        ++row;
        previous_title = item.chapter_title;
        any = true;
    }
    return false;
}

static void Put32(std::vector<uint8_t>& bytes, uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
}

static void Put64(std::vector<uint8_t>& bytes, uint64_t value) {
    Put32(bytes, static_cast<uint32_t>(value));
    Put32(bytes, static_cast<uint32_t>(value >> 32));
}

static uint32_t Fnv1a(const std::vector<uint8_t>& bytes, size_t length) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static bool WriteFile(const std::string& path, const std::vector<uint8_t>& bytes) {
    FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) {
        return false;
    }
    const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    std::fclose(file);
    return ok;
}

static uint32_t ReadU32(const std::string& path, size_t offset) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) {
        return 0;
    }
    std::fseek(file, static_cast<long>(offset), SEEK_SET);
    uint8_t buf[4] = {};
    const bool ok = std::fread(buf, 1, 4, file) == 4;
    std::fclose(file);
    if (!ok) {
        return 0;
    }
    return static_cast<uint32_t>(buf[0]) | (static_cast<uint32_t>(buf[1]) << 8) |
           (static_cast<uint32_t>(buf[2]) << 16) | (static_cast<uint32_t>(buf[3]) << 24);
}

int main() {
    // ---- 词／句／段扩选 ----
    Page page;
    page.items.push_back(MakeItem("你好世界。再見了。", 0, 0));
    page.items.push_back(MakeItem("第二段開始了。", 1, 27, true));
    Check("word cjk single char", SelectionExpandWord(page, HitAt(page, 0, 6)).text == "世");
    Check("sentence after terminator",
          SelectionExpandSentence(page, SelectionExpandWord(page, HitAt(page, 0, 15))).text == "再見了。");
    Check("sentence before terminator",
          SelectionExpandSentence(page, SelectionExpandWord(page, HitAt(page, 0, 0))).text == "你好世界。");
    Check("paragraph first",
          SelectionExpandParagraph(page, SelectionExpandWord(page, HitAt(page, 0, 6))).text ==
              "你好世界。再見了。");
    Check("paragraph second",
          SelectionExpandParagraph(page, SelectionExpandWord(page, HitAt(page, 1, 0))).text == "第二段開始了。");

    Page quote_page;
    quote_page.items.push_back(MakeItem("他說：「你好。」走了。", 0, 0));
    Check("sentence inside quotes",
          SelectionExpandSentence(quote_page, SelectionExpandWord(quote_page, HitAt(quote_page, 0, 12))).text ==
              "他說：「你好。」");
    Check("sentence after closing quote",
          SelectionExpandSentence(quote_page, SelectionExpandWord(quote_page, HitAt(quote_page, 0, 24))).text ==
              "走了。");

    Page en_page;
    en_page.items.push_back(MakeItem("hello world, don't stop", 0, 0));
    Check("word english", SelectionExpandWord(en_page, HitAt(en_page, 0, 7)).text == "world");
    Check("word apostrophe", SelectionExpandWord(en_page, HitAt(en_page, 0, 15)).text == "don't");

    Page cross_page;
    cross_page.items.push_back(MakeItem("one two. ", 0, 0));
    cross_page.items.push_back(MakeItem("three four.", 1, 9, true));
    Check("R18 text across paragraphs keeps separator",
          SelectionTextForRange(cross_page, {0, 0, 4}, {0, 1, 14}) == "two. \nthree");

    // ---- 字节段 ----
    PageItem item = MakeItem("abcdefgh", 5, 100);
    size_t begin = 0, end = 0;
    Check("byte span middle",
          SelectionItemByteSpan(item, BookSourceRange{{0, 5, 102}, {0, 5, 105}}, begin, end) && begin == 2 &&
              end == 5);
    Check("byte span no overlap",
          !SelectionItemByteSpan(item, BookSourceRange{{0, 6, 0}, {0, 6, 4}}, begin, end));
    PageItem hyphen = MakeItem("hello-", 5, 100, false, true);
    Check("byte span excludes display hyphen",
          SelectionItemByteSpan(hyphen, BookSourceRange{{0, 5, 100}, {0, 5, 105}}, begin, end) && begin == 0 &&
              end == 5);

    // ---- .bmk v2 ----
    Check("entry cap", BookBookmarkStore::kMaxEntryBytes == 1652);
    Check("file cap", BookBookmarkStore::kMaxFileBytes == 36 + 256 * 1652);
    const std::string book = "/tmp/p2test/book.txt";
    const std::string bmk = book + ".bmk";
    std::remove(bmk.c_str());
    std::remove((bmk + ".tmp").c_str());
    // 手工写 v1 档：一条书签，验证迁移补默认值。
    std::vector<uint8_t> v1{'B', 'K', 'M', '1'};
    Put32(v1, 1);
    Put64(v1, 12345);
    Put64(v1, 1700000000);
    Put32(v1, 1);
    Put32(v1, 1);
    Put32(v1, 7);
    Put32(v1, 0);
    Put32(v1, 0);
    Put32(v1, 100);
    Put32(v1, 0);
    Put32(v1, 0);
    Put32(v1, 106);
    Put32(v1, 3);
    Put64(v1, 1700000001);
    const std::string excerpt = "abc";
    Put32(v1, excerpt.size());
    v1.insert(v1.end(), excerpt.begin(), excerpt.end());
    Put32(v1, Fnv1a(v1, v1.size()));
    Check("write v1 fixture", WriteFile(bmk, v1));
    BookBookmarkStore store;
    store.Load(book, 12345, 1700000000, 1, false);
    Check("v1 loads", store.Error().empty() && store.Entries().size() == 1);
    if (store.Entries().size() == 1) {
        const auto& e = store.Entries()[0];
        Check("v1 defaults", e.type == BookBookmarkType::kBookmark && e.note.empty() && e.person_id.empty() &&
                                 e.excerpt == "abc");
    }
    BookBookmark hl;
    hl.start = {0, 0, 200};
    hl.end = {0, 0, 209};
    hl.page = 5;
    hl.added_at = 1700000002;
    hl.excerpt = "畫線摘錄";
    hl.type = BookBookmarkType::kHighlight;
    hl.note = "備註文字";
    hl.note_source = BookNoteSource::kAi;
    hl.person_id = "p1";
    std::string error;
    Check("add highlight", store.Add(hl, error));
    Check("saved as v2", ReadU32(bmk, 4) == 2);
    BookBookmarkStore reloaded;
    reloaded.Load(book, 12345, 1700000000, 1, false);
    Check("v2 reloads", reloaded.Error().empty() && reloaded.Entries().size() == 2);
    const BookBookmark* found = nullptr;
    for (const auto& e : reloaded.Entries()) {
        if (e.type == BookBookmarkType::kHighlight) {
            found = &e;
        }
    }
    Check("v2 fields kept",
          found != nullptr && found->note == "備註文字" && found->note_source == BookNoteSource::kAi &&
              found->person_id == "p1" && found->excerpt == "畫線摘錄" && found->style == 0);
    if (found != nullptr) {
        BookBookmark updated = *found;
        updated.note = "改過的備註";
        Check("update note", reloaded.Update(found->id, updated, error));
        BookBookmarkStore reloaded2;
        reloaded2.Load(book, 12345, 1700000000, 1, false);
        bool note_ok = false;
        for (const auto& e : reloaded2.Entries()) {
            if (e.id == found->id && e.note == "改過的備註") {
                note_ok = true;
            }
        }
        Check("update persisted", note_ok);
    }
    // ---- P3 备註：AI 答案存成备註（type=kNote, source=kAi）、改寫、清空回畫線、刪除 ----
    BookBookmarkStore p3base;
    p3base.Load(book, 12345, 1700000000, 1, false);
    Check("p3 base loads", p3base.Error().empty() && p3base.Entries().size() == 2);
    BookBookmark ai_note;
    ai_note.start = {0, 0, 400};
    ai_note.end = {0, 0, 409};
    ai_note.page = 5;
    ai_note.added_at = 1700000003;
    ai_note.excerpt = "AI 問答選取";
    ai_note.type = BookBookmarkType::kNote;
    ai_note.note = "AI 答案文字";
    ai_note.note_source = BookNoteSource::kAi;
    ai_note.person_id = "p1";
    Check("add ai note", p3base.Add(ai_note, error));
    BookBookmarkStore reloaded3;
    reloaded3.Load(book, 12345, 1700000000, 1, false);
    const BookBookmark* ai_found = nullptr;
    for (const auto& e : reloaded3.Entries()) {
        if (e.type == BookBookmarkType::kNote && e.note_source == BookNoteSource::kAi) {
            ai_found = &e;
        }
    }
    Check("ai note reloads",
          ai_found != nullptr && ai_found->note == "AI 答案文字" && ai_found->excerpt == "AI 問答選取" &&
              ai_found->person_id == "p1");
    if (ai_found != nullptr) {
        // 注意：Update() 會 swap entries_ 緩衝區，舊指標隨即懸空；先取 id，之後用值複本。
        const uint32_t ai_id = ai_found->id;
        BookBookmark edited = *ai_found;
        edited.note = "手寫改過";
        edited.note_source = BookNoteSource::kManual;
        Check("update ai note to manual", reloaded3.Update(ai_id, edited, error));
        BookBookmark cleared = edited;
        cleared.note.clear();
        cleared.type = BookBookmarkType::kHighlight;
        cleared.note_source = BookNoteSource::kManual;
        Check("clear note back to highlight", reloaded3.Update(ai_id, cleared, error));
        BookBookmarkStore reloaded4;
        reloaded4.Load(book, 12345, 1700000000, 1, false);
        bool cleared_ok = false;
        for (const auto& e : reloaded4.Entries()) {
            if (e.id == ai_id && e.type == BookBookmarkType::kHighlight && e.note.empty()) {
                cleared_ok = true;
            }
        }
        Check("cleared note persisted", cleared_ok);
        Check("remove note", reloaded4.Remove({ai_id}, error));
        BookBookmarkStore reloaded5;
        reloaded5.Load(book, 12345, 1700000000, 1, false);
        Check("removed note gone", reloaded5.Entries().size() == 2);
    }
    BookBookmark too_long;
    too_long.start = {0, 0, 500};
    too_long.end = {0, 0, 503};
    too_long.excerpt = "x";
    too_long.note = std::string(769, 'a');
    Check("note over cap rejected", !p3base.Add(too_long, error));
    BookBookmark ghost;
    ghost.start = {0, 0, 500};
    ghost.end = {0, 0, 503};
    ghost.excerpt = "x";
    Check("update missing id fails", !p3base.Update(9999, ghost, error));
    // ---- 长按命中既有画线去重（89.37）：FindBookmarkAtSource / FindBookmarkForRange ----
    // 向量按 Entries() 的 id 降冪排；同范围重复时永远是最新一则先被命中。
    std::vector<BookBookmark> marks;
    {
        BookBookmark m;
        m.id = 5; m.start = {0, 0, 100}; m.end = {0, 0, 109}; m.page = 5;
        m.type = BookBookmarkType::kHighlight; m.excerpt = "newest";
        marks.push_back(m);
        m.id = 4; m.start = {0, 0, 300}; m.end = {0, 0, 309}; m.page = 5;
        m.type = BookBookmarkType::kBookmark; m.excerpt = "plain";
        marks.push_back(m);
        m.id = 3; m.start = {0, 0, 100}; m.end = {0, 0, 109}; m.page = 9;
        m.type = BookBookmarkType::kHighlight; m.excerpt = "other page";
        marks.push_back(m);
        m.id = 2; m.start = {0, 0, 200}; m.end = {0, 0, 209}; m.page = 5;
        m.type = BookBookmarkType::kNote; m.excerpt = "note"; m.note = "n";
        marks.push_back(m);
        m.id = 1; m.start = {0, 0, 100}; m.end = {0, 0, 109}; m.page = 5;
        m.type = BookBookmarkType::kHighlight; m.excerpt = "oldest";
        marks.push_back(m);
    }
    auto AtId = [&](const BookSourcePosition& pos, int page) {
        const auto* e = FindBookmarkAtSource(marks, pos, page);
        return e != nullptr ? e->id : 0u;
    };
    auto RangeId = [&](const BookSourceRange& r, bool exact) {
        const auto* e = FindBookmarkForRange(marks, r, exact);
        return e != nullptr ? e->id : 0u;
    };
    Check("long-press inside highlight finds newest duplicate", AtId({0, 0, 105}, 5) == 5);
    Check("long-press at range start hits", AtId({0, 0, 100}, 5) == 5);
    Check("long-press at range end misses (half-open)", AtId({0, 0, 109}, 5) == 0);
    Check("long-press on other page finds that page entry", AtId({0, 0, 105}, 9) == 3);
    Check("long-press inside note hits", AtId({0, 0, 205}, 5) == 2);
    Check("long-press on plain bookmark misses", AtId({0, 0, 305}, 5) == 0);
    Check("long-press on unmarked text misses", AtId({0, 0, 150}, 5) == 0);
    Check("exact range finds existing", RangeId({{0, 0, 100}, {0, 0, 109}}, true) == 5);
    Check("partial range is not exact", RangeId({{0, 0, 102}, {0, 0, 120}}, true) == 0);
    Check("partial range overlaps existing", RangeId({{0, 0, 102}, {0, 0, 120}}, false) == 5);
    Check("range touching at boundary does not overlap", RangeId({{0, 0, 90}, {0, 0, 100}}, false) == 0);
    Check("range overlapping by one byte overlaps", RangeId({{0, 0, 90}, {0, 0, 101}}, false) == 5);
    Check("disjoint range misses", RangeId({{0, 0, 400}, {0, 0, 409}}, false) == 0);
    // 损坏档案：Load 失败、error_ 非空挡 Save、原档保留。
    FILE* corrupt = std::fopen(bmk.c_str(), "r+b");
    if (corrupt) {
        std::fseek(corrupt, 40, SEEK_SET);
        const uint8_t flip = 0xFF;
        std::fwrite(&flip, 1, 1, corrupt);
        std::fclose(corrupt);
    }
    BookBookmarkStore broken;
    broken.Load(book, 12345, 1700000000, 1, false);
    Check("corrupt load fails", !broken.Error().empty());
    BookBookmark extra;
    extra.start = {0, 0, 300};
    extra.end = {0, 0, 303};
    extra.excerpt = "x";
    Check("corrupt blocks save", !broken.Add(extra, error));

    // ---- 直排 RTL 命中（89.34：照片頁重現）----
    // 章名列 + 6 列正文，RTL（章名在最右），段距 56；行距 36 使 7 列剛好排滿 636 寬。
    // 預期：觸控點落在光柵哪一列，就命中該列的 item；現行碼以 LTR 順序查列，
    // 左側觸控會回到 item 0（章標題），右側／鏡像段距帶觸控會不命中、掉回翻頁。
    lv_font_t vfont{};
    vfont.line_height = 40;
    vfont.base_line = 32;
    TextStyle vstyle;
    vstyle.line_gap = 36;
    Page vpage;
    {
        PageItem title = MakeItem("第二章我的兒子天生具有非凡的才能嗎？", 0, 0);
        title.chapter_title = true;
        vpage.items.push_back(title);
        const char* cols[] = {"因為能夠說自己受到了神的特別眷顧", "有人無數次這樣告訴我",
                              "有某種使自己能做別人不", "非常愉快的事但說實話",
                              "我曾向一千多人否認過這一點", "我的大多數朋友和熟人"};
        uint32_t begin = 60;
        for (int i = 0; i < 6; ++i) {
            PageItem col = MakeItem(cols[i], static_cast<uint32_t>(i + 1), begin, i == 0);
            col.justify = true;
            vpage.items.push_back(col);
            begin += static_cast<uint32_t>(std::string(cols[i]).size());
        }
    }
    const int kVW = 636, kVH = 1000;
    auto HitV = [&](int x, int y, bool rtl) {
        return SelectionHitTest(vpage, &vfont, 10, 56, kVW, kVH, vstyle, x, y, true, rtl);
    };
    int lo = 0, hi = 0;
    // 照片 1：拇指在最左列（渲染上最左一列 item 6），現行碼命中 item 0 章標題。
    if (RenderedColumn(vpage, &vfont, kVW, 10, 56, 36, 6, true, lo, hi)) {
        const auto hit = HitV((lo + hi) / 2, 100, true);
        Check("vertical rtl leftmost column hits last item", hit.found && hit.item_index == 6);
    } else {
        Check("vertical rtl leftmost column hits last item", false);
    }
    // 章名列（最右）：應命中 item 0，現行碼命中最左列。
    if (RenderedColumn(vpage, &vfont, kVW, 10, 56, 36, 0, true, lo, hi)) {
        const auto hit = HitV((lo + hi) / 2, 100, true);
        Check("vertical rtl title column hits item 0", hit.found && hit.item_index == 0);
    } else {
        Check("vertical rtl title column hits item 0", false);
    }
    // 中間列：應命中對應列，現行碼鏡像錯列。
    if (RenderedColumn(vpage, &vfont, kVW, 10, 56, 36, 3, true, lo, hi)) {
        const auto hit = HitV((lo + hi) / 2, 100, true);
        Check("vertical rtl middle column hits item 3", hit.found && hit.item_index == 3);
    } else {
        Check("vertical rtl middle column hits item 3", false);
    }
    // 鏡像後的章名段距帶（LTR 位置的空隙，渲染上有字的第 5 列）：現行碼不命中、掉回翻頁。
    {
        const auto vlayout = MakeTextLineLayout(&vfont, kVW, 10, true, 36);
        const int mirror_gap_x = vlayout.CellHeight(0) + ReaderParagraphGap(56, true) / 2;
        const auto hit = HitV(mirror_gap_x, 100, true);
        Check("vertical rtl mirrored gap hits rendered item", hit.found && hit.item_index == 5);
    }
    // 右緣章名列內側：現行碼 x 超出 LTR 累計寬、不命中、掉回翻頁。
    if (RenderedColumn(vpage, &vfont, kVW, 10, 56, 36, 0, true, lo, hi)) {
        const auto hit = HitV(hi - 6, 100, true);
        Check("vertical rtl right edge title hits item 0", hit.found && hit.item_index == 0);
    } else {
        Check("vertical rtl right edge title hits item 0", false);
    }
    // 真實段距帶（章名列左側空隙）：渲染上無字，本版仍不命中（放寬命中屬待定案行為）。
    if (RenderedColumn(vpage, &vfont, kVW, 10, 56, 36, 0, true, lo, hi)) {
        const auto hit = HitV(lo - ReaderParagraphGap(56, true) / 2, 100, true);
        Check("vertical rtl real gap still misses", !hit.found);
    } else {
        Check("vertical rtl real gap still misses", false);
    }
    // LTR 直排對照：列順序與命中一致，修復不可弄壞。
    if (RenderedColumn(vpage, &vfont, kVW, 10, 56, 36, 3, false, lo, hi)) {
        const auto hit = HitV((lo + hi) / 2, 100, false);
        Check("vertical ltr middle column hits item 3", hit.found && hit.item_index == 3);
    } else {
        Check("vertical ltr middle column hits item 3", false);
    }
    // 橫排對照：第二行命中 item 1。
    {
        Page hpage;
        hpage.items.push_back(MakeItem("第一行文字內容", 0, 0));
        hpage.items.push_back(MakeItem("第二行文字內容", 1, 21));
        const auto hlayout = MakeTextLineLayout(&vfont, kVH, 10, false, 36);
        const int hy = hlayout.CellHeight(0) + hlayout.CellHeight(1) / 2;
        const auto hhit = SelectionHitTest(hpage, &vfont, 10, 56, kVW, kVH, vstyle, 100, hy, false, false);
        Check("horizontal second row hits item 1", hhit.found && hhit.item_index == 1);
    }

    // R1：擴段後區內點按移較近端（舊快取序號會誤移起點）。
    {
        Page page;
        page.items.push_back(MakeItem("第一行文字。", 0, 0, true));
        page.items.push_back(MakeItem("第二行文字。", 0, 18));
        page.items.push_back(MakeItem("第三行文字。", 0, 36));
        page.items.push_back(MakeItem("第四行文字。", 0, 54));
        const auto para = SelectionExpandParagraph(page, SelectionExpandWord(page, HitAt(page, 1, 0)));
        Check("R1 tap near end after expand moves end",
              !SelectionTapMovesStart(page, para, HitAt(page, 3, 0)));
        Check("R1 tap near start after expand moves start",
              SelectionTapMovesStart(page, para, HitAt(page, 0, 3)));
        SelectionHit outside = HitAt(page, 0, 0);
        outside.source = {0, 0, 0};
        SelectionRange mid;
        mid.start = {0, 0, 18};
        mid.end = {0, 0, 54};
        Check("R1 tap before range moves start", SelectionTapMovesStart(page, mid, outside));
        SelectionHit after = HitAt(page, 3, 0);
        after.source = {0, 0, 60};
        Check("R1 tap after range moves end", !SelectionTapMovesStart(page, mid, after));
    }

    // S1：區內點按改字元序號距離——同行右半移終點、左半移起點，
    // 跨行等行距以字元序號決勝（舊行距判斷同行／等距永遠移起點）。
    {
        // 同行 ASCII 10 字全選：左半移起點、右半移終點、正中間等距移起點。
        Page page;
        page.items.push_back(MakeItem("0123456789", 0, 0));
        SelectionRange full;
        full.start = {0, 0, 0};
        full.end = {0, 0, 10};
        Check("S1 same line left half moves start", SelectionTapMovesStart(page, full, HitAt(page, 0, 2)));
        Check("S1 same line right half moves end", !SelectionTapMovesStart(page, full, HitAt(page, 0, 8)));
        Check("S1 same line just right of middle moves end",
              !SelectionTapMovesStart(page, full, HitAt(page, 0, 6)));
        Check("S1 same line exact middle tie moves start", SelectionTapMovesStart(page, full, HitAt(page, 0, 5)));
        // 同行 CJK 10 字（每字 3 bytes）：第 8 字（右半）移終點、第 2 字移起點。
        Page cjk;
        cjk.items.push_back(MakeItem("你好世界再見了朋友們", 0, 0));
        SelectionRange cjk_full;
        cjk_full.start = {0, 0, 0};
        cjk_full.end = {0, 0, 30};
        Check("S1 same line cjk left moves start", SelectionTapMovesStart(cjk, cjk_full, HitAt(cjk, 0, 3)));
        Check("S1 same line cjk right moves end", !SelectionTapMovesStart(cjk, cjk_full, HitAt(cjk, 0, 21)));
        // 選區非整行（第 2..8 字）：中點在第 5 字，右側第 6 字移終點、左側第 3 字移起點。
        SelectionRange part;
        part.start = {0, 0, 6};
        part.end = {0, 0, 24};
        Check("S1 partial line left of midpoint moves start",
              SelectionTapMovesStart(cjk, part, HitAt(cjk, 0, 9)));
        Check("S1 partial line right of midpoint moves end",
              !SelectionTapMovesStart(cjk, part, HitAt(cjk, 0, 18)));
        // 跨行等行距：3 行各 10 字全選，點中間行——行距兩端皆 1，
        // 以字元序號決勝：中間行右半（序號 18，距終 12）移終點，左半移起點。
        Page multi;
        multi.items.push_back(MakeItem("0123456789", 0, 0));
        multi.items.push_back(MakeItem("0123456789", 0, 10));
        multi.items.push_back(MakeItem("0123456789", 0, 20));
        SelectionRange multi_full;
        multi_full.start = {0, 0, 0};
        multi_full.end = {0, 0, 30};
        Check("S1 cross line equal rows right chars move end",
              !SelectionTapMovesStart(multi, multi_full, HitAt(multi, 1, 8)));
        Check("S1 cross line equal rows left chars move start",
              SelectionTapMovesStart(multi, multi_full, HitAt(multi, 1, 2)));
        Check("S1 cross line exact char middle tie moves start",
              SelectionTapMovesStart(multi, multi_full, HitAt(multi, 1, 5)));
        // 直排：單欄 10 字，攤平序即欄內閱讀序——點欄下半（第 8 字）移終點、上半移起點。
        Page vcol;
        vcol.items.push_back(MakeItem("你好世界再見了朋友們", 0, 0));
        Check("S1 vertical column lower half moves end",
              !SelectionTapMovesStart(vcol, cjk_full, HitAt(vcol, 0, 21)));
        Check("S1 vertical column upper half moves start",
              SelectionTapMovesStart(vcol, cjk_full, HitAt(vcol, 0, 3)));
    }

    // R7：段距帶長按吸附最近行（橫排）／欄（直排），頁尾遠處不吸附。
    {
        Page page;
        page.items.push_back(MakeItem("第一段文字內容", 0, 0));
        page.items.push_back(MakeItem("第二段文字內容", 1, 21, true));
        const auto layout = MakeTextLineLayout(&vfont, kVH, 10, false, 36);
        const int cell0 = layout.CellHeight(0);
        const int gap = ReaderParagraphGap(56, false);
        const auto near_second =
            SelectionHitTestSnap(page, &vfont, 10, 56, kVW, kVH, vstyle, 100, cell0 + gap - 2, false, false);
        Check("R7 horizontal gap snaps to nearer row below", near_second.found && near_second.item_index == 1);
        const auto near_first =
            SelectionHitTestSnap(page, &vfont, 10, 56, kVW, kVH, vstyle, 100, cell0 + 2, false, false);
        Check("R7 horizontal gap snaps to nearer row above", near_first.found && near_first.item_index == 0);
        const auto direct_gap =
            SelectionHitTest(page, &vfont, 10, 56, kVW, kVH, vstyle, 100, cell0 + gap / 2, false, false);
        Check("R7 plain hit test still misses gap", !direct_gap.found);
        const auto far =
            SelectionHitTestSnap(page, &vfont, 10, 56, kVW, kVH, vstyle, 100, kVH - 5, false, false);
        Check("R7 far below last row does not snap", !far.found);
        int lo = 0, hi = 0;
        if (RenderedColumn(vpage, &vfont, kVW, 10, 56, 36, 0, true, lo, hi)) {
            const int gap_x = lo - ReaderParagraphGap(56, true) / 2;
            const auto vsnap = SelectionHitTestSnap(vpage, &vfont, 10, 56, kVW, kVH, vstyle, gap_x, 100, true, true);
            Check("R7 vertical gap snaps to nearest column", vsnap.found);
        } else {
            Check("R7 vertical gap snaps to nearest column", false);
        }
    }

    // R8＋S3：動作列移頂用終點實際下緣座標（SelectionEndBottomY），
    // 不用 item 序號比例；位置加遲滯帶（SelectionBarAtTop 純函式）：
    // 進下 1/4 移頂、回上 1/2 回底、中間帶維持現況。
    // vfont 行高 40、line_gap 36、頁高 1000：橫排 layout count=13，
    // 行下緣依序約 76/153/230/307/384/461/538/615/692/769/.../1000。
    {
        auto EndBottom = [&](const Page& page, const BookSourcePosition& end, bool vertical) {
            return SelectionEndBottomY(page, &vfont, 10, 56, kVW, kVH, vstyle, end, vertical);
        };
        // 進入選取模式（遲滯重置、在底）依當下位置決定。
        auto InitialAtTop = [&](const Page& page, const BookSourcePosition& end, bool vertical) {
            return SelectionBarAtTop(EndBottom(page, end, vertical), kVH, false);
        };
        // 橫排滿頁 13 行：上／中／中間帶（第 9 行下緣約 692）留底，
        // 下 1/4（第 10 行約 769）與末行移頂。
        Page full;
        for (int i = 0; i < 13; ++i) {
            full.items.push_back(MakeItem("正文內容文字", static_cast<uint32_t>(i), static_cast<uint32_t>(i * 30)));
        }
        Check("R8 horizontal top end bottom in upper half", EndBottom(full, {0, 0, 3}, false) <= kVH / 2);
        Check("S3 horizontal top stays bottom", !InitialAtTop(full, {0, 0, 3}, false));
        Check("S3 horizontal middle stays bottom", !InitialAtTop(full, {0, 6, 183}, false));
        Check("S3 horizontal hysteresis band stays bottom initially",
              !InitialAtTop(full, {0, 8, 243}, false));
        Check("S3 horizontal bottom quarter moves top", InitialAtTop(full, {0, 9, 273}, false));
        Check("S3 horizontal last row moves top", InitialAtTop(full, {0, 12, 363}, false));
        // 已在頂部時終點退回中間帶不回底（帶內不翻跳），退回上半才回底。
        Check("S3 horizontal band holds top",
              SelectionBarAtTop(EndBottom(full, {0, 8, 243}, false), kVH, true));
        Check("S3 horizontal back to upper half returns bottom",
              !SelectionBarAtTop(EndBottom(full, {0, 0, 3}, false), kVH, true));
        // 橫排短頁（章末 4 行，文字只佔上方）：最後一行仍在上半部，
        // 舊比例判斷 4*3>4*2 會誤判移頂。
        Page short_page;
        for (int i = 0; i < 4; ++i) {
            short_page.items.push_back(
                MakeItem("正文內容文字", static_cast<uint32_t>(i), static_cast<uint32_t>(i * 30)));
        }
        Check("S3 horizontal short page last row stays bottom", !InitialAtTop(short_page, {0, 3, 93}, false));
        // 章名兩行佔兩列：終點在章名第二行留底，終點在頁末移頂。
        Page titled;
        PageItem title = MakeItem("第一章\n章名標題", 0, 0);
        title.chapter_title = true;
        titled.items.push_back(title);
        for (int i = 0; i < 11; ++i) {
            titled.items.push_back(
                MakeItem("正文內容文字", static_cast<uint32_t>(i + 1), static_cast<uint32_t>(60 + i * 30)));
        }
        Check("S3 horizontal title second line stays bottom", !InitialAtTop(titled, {0, 0, 13}, false));
        Check("S3 horizontal titled page last row moves top", InitialAtTop(titled, {0, 11, 363}, false));

        // 直排 7 欄、每欄 20 字（字步進 40）：下緣看終點字元 y，
        // 與欄位序（左右）無關。舊比例判斷兩方向都反（Abel 實機回報）。
        Page vcols;
        std::string col_text;
        for (int i = 0; i < 20; ++i) {
            col_text += "字";
        }
        for (int i = 0; i < 7; ++i) {
            vcols.items.push_back(MakeItem(col_text, static_cast<uint32_t>(i), static_cast<uint32_t>(i * 90)));
        }
        // 最後一欄（最左）上方 2 字：下緣 80，留底（舊判斷移頂）。
        Check("R8 vertical last column top end bottom", EndBottom(vcols, {0, 6, 546}, true) == 80);
        Check("S3 vertical last column top stays bottom", !InitialAtTop(vcols, {0, 6, 546}, true));
        // 第一欄（最右）下方 18 字：下緣 720 在中間帶——初始留底、
        // 已在頂維持頂；20 字下緣 800 進下 1/4 移頂（舊判斷留底遮字）。
        Check("R8 vertical first column 18 glyphs end bottom", EndBottom(vcols, {0, 0, 54}, true) == 720);
        Check("S3 vertical band stays bottom initially", !InitialAtTop(vcols, {0, 0, 54}, true));
        Check("S3 vertical band holds top", SelectionBarAtTop(EndBottom(vcols, {0, 0, 54}, true), kVH, true));
        Check("S3 vertical first column bottom moves top", InitialAtTop(vcols, {0, 0, 60}, true));
        // 中間欄中段 10 字：下緣 400，留底；同欄 20 字下緣 800 移頂。
        Check("S3 vertical middle column middle stays bottom", !InitialAtTop(vcols, {0, 3, 300}, true));
        Check("S3 vertical middle column bottom moves top", InitialAtTop(vcols, {0, 3, 330}, true));
        // 段首縮進 2 字（top=80）：16 字下緣 720 中間帶初始留底，
        // 17 字下緣 760 進下 1/4 移頂。
        Page vindent;
        PageItem indented = MakeItem(col_text, 0, 0);
        indented.para_indent = true;
        vindent.items.push_back(indented);
        Check("S3 vertical indent band stays bottom initially", !InitialAtTop(vindent, {0, 0, 48}, true));
        Check("S3 vertical indent bottom quarter moves top", InitialAtTop(vindent, {0, 0, 51}, true));
        // 終點未知（空頁）：下緣 -1，遲滯維持現況不翻跳。
        Page empty_page;
        Check("R8 empty page end bottom unknown", EndBottom(empty_page, {0, 0, 0}, false) == -1);
        Check("S3 unknown end holds bottom", !SelectionBarAtTop(-1, kVH, false));
        Check("S3 unknown end holds top", SelectionBarAtTop(-1, kVH, true));
    }

    // S3 純函式界線（頁高 1000：上 1/2=500、下 1/4 界線=750）。
    {
        Check("S3 at 750 from bottom stays bottom", !SelectionBarAtTop(750, 1000, false));
        Check("S3 at 751 from bottom moves top", SelectionBarAtTop(751, 1000, false));
        Check("S3 at 1000 from bottom moves top", SelectionBarAtTop(1000, 1000, false));
        Check("S3 at 501 from top holds top", SelectionBarAtTop(501, 1000, true));
        Check("S3 at 500 from top returns bottom", !SelectionBarAtTop(500, 1000, true));
        Check("S3 at 0 from top returns bottom", !SelectionBarAtTop(0, 1000, true));
        Check("S3 band 600 holds bottom", !SelectionBarAtTop(600, 1000, false));
        Check("S3 band 600 holds top", SelectionBarAtTop(600, 1000, true));
        Check("S3 invalid page height holds state",
              SelectionBarAtTop(900, 0, true) && !SelectionBarAtTop(900, 0, false));
        // 連續微調序列：進下 1/4 移頂後在帶內來回不翻跳，
        // 回上 1/2 回底後帶內來回也不翻跳，再進下 1/4 才再移頂。
        bool at_top = false;
        at_top = SelectionBarAtTop(760, 1000, at_top);
        bool held_top = at_top;
        for (int y : {740, 620, 700, 510, 749}) {
            at_top = SelectionBarAtTop(y, 1000, at_top);
            held_top = held_top && at_top;
        }
        Check("S3 sequence band oscillation holds top", held_top);
        at_top = SelectionBarAtTop(500, 1000, at_top);
        bool held_bottom = !at_top;
        for (int y : {620, 740, 560, 750}) {
            at_top = SelectionBarAtTop(y, 1000, at_top);
            held_bottom = held_bottom && !at_top;
        }
        Check("S3 sequence band oscillation holds bottom", held_bottom);
        Check("S3 sequence re-entering bottom quarter moves top again",
              SelectionBarAtTop(751, 1000, at_top));
    }

    // ---- S5/S7：附加來源保留＋768 bytes 截斷判定（純函式）----
    Check("S5 append keeps manual", BookNoteSourceForAiSave(true) == BookNoteSource::kManual);
    Check("S5 replace/new is ai", BookNoteSourceForAiSave(false) == BookNoteSource::kAi);
    {
        bool truncated = true;
        Check("S7 exact fit not truncated",
              TruncateUtf8Bytes(std::string(768, 'a'), 768, &truncated).size() == 768 && !truncated);
        Check("S7 ascii over truncated",
              TruncateUtf8Bytes(std::string(769, 'a'), 768, &truncated).size() == 768 && truncated);
        // 256 個中文字 = 768 bytes 恰好；257 字截回 256 字（字元邊界）。
        std::string cjk;
        for (int i = 0; i < 257; ++i) cjk += "\xe5\x82\x99";  // 備
        const std::string cut = TruncateUtf8Bytes(cjk, 768, &truncated);
        Check("S7 cjk truncates at char boundary", cut.size() == 768 && truncated && cut == cjk.substr(0, 768));
        // 上限落在字元中間（767）時退到前一字元邊界（765），不留半個字。
        Check("S7 mid-char limit backs off", TruncateUtf8Bytes(cjk, 767, &truncated).size() == 765 && truncated);
        Check("S7 short text untouched", TruncateUtf8Bytes("abc", 768, &truncated) == "abc" && !truncated);
        Check("S7 null flag ok", TruncateUtf8Bytes(cjk, 768).size() == 768);
        // 附加情境：手寫 700 bytes＋空行＋答案，整段截斷判定為真。
        const std::string appended = std::string(700, 'a') + "\n\n" + std::string(200, 'b');
        Check("S7 append overflow truncated",
              TruncateUtf8Bytes(appended, 768, &truncated).size() == 768 && truncated);
    }

    // ---- S4：問 AI 關閉恢復選取的資格判定（純函式）----
    {
        using Phase = SelectionRestorePhase;
        using Trigger = SelectionRestoreTrigger;
        auto Eligible = [](Phase phase, Trigger trigger, bool same_book, bool same_page, bool range_valid,
                           bool reader_ready, bool selection_active) {
            return SelectionRestoreEligible(phase, trigger, same_book, same_page, range_valid, reader_ready,
                                            selection_active);
        };
        // 文字問答關面板、同書同頁：恢復。
        Check("S4 text close restores",
              Eligible(Phase::kInAsk, Trigger::kAskPanelClosed, true, true, true, true, false));
        // 語音回書重開完成、同書同頁：恢復。
        Check("S4 voice reopen restores",
              Eligible(Phase::kAwaitingResume, Trigger::kBookReopened, true, true, true, true, false));
        // 無暫存（整頁問／編輯器入口）：不恢復。
        Check("S4 no pending no restore",
              !Eligible(Phase::kNone, Trigger::kAskPanelClosed, true, true, true, true, false));
        Check("S4 no pending reopen no restore",
              !Eligible(Phase::kNone, Trigger::kBookReopened, true, true, true, true, false));
        // 階段與觸發不配對：語音進行中書重開（中途離開另開書）不恢復；
        // 已啟動回書後面板關閉事件不重複恢復。
        Check("S4 in-ask reopen no restore",
              !Eligible(Phase::kInAsk, Trigger::kBookReopened, true, true, true, true, false));
        Check("S4 awaiting panel-close no restore",
              !Eligible(Phase::kAwaitingResume, Trigger::kAskPanelClosed, true, true, true, true, false));
        // 頁面已變：換書、翻頁、範圍無效、畫面未就緒、選取進行中皆不恢復。
        Check("S4 different book no restore",
              !Eligible(Phase::kInAsk, Trigger::kAskPanelClosed, false, true, true, true, false));
        Check("S4 different page no restore",
              !Eligible(Phase::kAwaitingResume, Trigger::kBookReopened, true, false, true, true, false));
        Check("S4 invalid range no restore",
              !Eligible(Phase::kInAsk, Trigger::kAskPanelClosed, true, true, false, true, false));
        Check("S4 reader not ready no restore",
              !Eligible(Phase::kInAsk, Trigger::kAskPanelClosed, true, true, true, false, false));
        Check("S4 selection already active no restore",
              !Eligible(Phase::kInAsk, Trigger::kAskPanelClosed, true, true, true, true, true));
    }

    // ---- S14：一格上一步快照（擴選／移端點前保留、復原退回、復原後清除）----
    {
        Page page;
        page.items.push_back(MakeItem("你好世界。再見了。", 0, 0));
        const auto word = SelectionExpandWord(page, HitAt(page, 0, 6));        // 世
        const auto sentence = SelectionExpandSentence(page, word);            // 你好世界。
        const auto para = SelectionExpandParagraph(page, sentence);           // 你好世界。再見了。
        SelectionUndoSnapshot snap;
        SelectionRange current = word;
        Check("S14 initially unavailable", !SelectionUndoAvailable(snap));
        Check("S14 apply without snapshot fails and keeps range",
              !SelectionUndoApply(snap, current) && SelectionRangesEqual(current, word));
        Check("S14 ranges equal same", SelectionRangesEqual(word, word));
        Check("S14 ranges equal different", !SelectionRangesEqual(word, sentence));
        // 擴句前存快照：快照＝擴句前的單字。
        Check("S14 capture on expand", SelectionUndoCapture(snap, current, sentence));
        current = sentence;
        Check("S14 available after capture", SelectionUndoAvailable(snap));
        // 擴選達界無變化不覆寫：再以 sentence→sentence 存，快照仍是單字。
        Check("S14 no-change capture rejected", !SelectionUndoCapture(snap, current, sentence));
        Check("S14 snapshot kept after no-change", SelectionRangesEqual(snap.range, word));
        // 再擴段：快照覆寫成擴段前的句子（只一格，退不回單字）。
        Check("S14 second capture overwrites", SelectionUndoCapture(snap, current, para));
        current = para;
        Check("S14 snapshot is previous step only", SelectionRangesEqual(snap.range, sentence));
        // 復原退回句子（含摘錄文字），快照清除、不可連續復原。
        Check("S14 undo returns previous range",
              SelectionUndoApply(snap, current) && SelectionRangesEqual(current, sentence) &&
                  current.text == sentence.text);
        Check("S14 snapshot cleared after undo", !SelectionUndoAvailable(snap));
        Check("S14 second undo fails", !SelectionUndoApply(snap, current) && SelectionRangesEqual(current, sentence));
        // 移端點同理：存目前範圍、復原退回。
        SelectionRange moved = sentence;
        moved.end = {0, 0, 6};
        moved.text = "你好";
        Check("S14 capture on endpoint move", SelectionUndoCapture(snap, current, moved));
        current = moved;
        Check("S14 undo endpoint move", SelectionUndoApply(snap, current) && SelectionRangesEqual(current, sentence));
        // 重置（進選取／恢復選取／離開選取）清除快照。
        SelectionUndoCapture(snap, current, para);
        SelectionUndoReset(snap);
        Check("S14 reset clears", !SelectionUndoAvailable(snap) && !SelectionUndoApply(snap, current));
        // 無效的目前範圍不存快照。
        Check("S14 invalid current not captured", !SelectionUndoCapture(snap, SelectionRange{}, para));
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
