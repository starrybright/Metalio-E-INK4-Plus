// Host tests for the font-list persistent cache and manual SFNT name-table
// parsing (89.27). Build:
//   g++ -std=c++17 -I main tools/book/test_font_list_cache.cc -o /tmp/test_font_list_cache
// Run: /tmp/test_font_list_cache [font.ttf|font.otf ...]
// With font arguments, also verifies the manual name-table parser picks the
// same localized family name as the FreeType path would (expected values are
// checked by the caller output).
#include <cstdio>
#include <string>
#include <vector>
#include "ui/common/drawing/font/font_list_cache.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

static void PutU16(std::vector<uint8_t>* out, uint16_t value) {
    out->push_back(static_cast<uint8_t>(value >> 8));
    out->push_back(static_cast<uint8_t>(value & 0xFF));
}

static void PutU32(std::vector<uint8_t>* out, uint32_t value) {
    out->push_back(static_cast<uint8_t>(value >> 24));
    out->push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    out->push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out->push_back(static_cast<uint8_t>(value & 0xFF));
}

static void PutUtf16Be(std::vector<uint8_t>* out, const std::u16string& text) {
    for (char16_t c : text) {
        PutU16(out, static_cast<uint16_t>(c));
    }
}

// 組一張最小 name table：zh-TW nameID16「源雲明體」＋ en nameID1 "GenWanMin"。
static std::vector<uint8_t> BuildNameTable() {
    std::vector<uint8_t> strings;
    std::vector<uint8_t> zh;
    PutUtf16Be(&zh, u"源雲明體");
    std::vector<uint8_t> en;
    PutUtf16Be(&en, u"GenWanMin");
    std::vector<uint8_t> table;
    PutU16(&table, 0);                    // format
    PutU16(&table, 2);                    // count
    PutU16(&table, 6 + 2 * 12);           // stringOffset
    // record 0: platform 3, encoding 1, language 0x0404, nameID 16
    PutU16(&table, 3);
    PutU16(&table, 1);
    PutU16(&table, 0x0404);
    PutU16(&table, 16);
    PutU16(&table, static_cast<uint16_t>(zh.size()));
    PutU16(&table, 0);
    // record 1: platform 3, encoding 1, language 0x0409, nameID 1
    PutU16(&table, 3);
    PutU16(&table, 1);
    PutU16(&table, 0x0409);
    PutU16(&table, 1);
    PutU16(&table, static_cast<uint16_t>(en.size()));
    PutU16(&table, static_cast<uint16_t>(zh.size()));
    table.insert(table.end(), zh.begin(), zh.end());
    table.insert(table.end(), en.begin(), en.end());
    return table;
}

static std::vector<uint8_t> BuildOffsetTable(uint32_t name_offset, uint32_t name_length, bool ttc) {
    std::vector<uint8_t> header;
    size_t base = 0;
    if (ttc) {
        header.insert(header.end(), {'t', 't', 'c', 'f'});
        PutU32(&header, 0x00010000);
        PutU32(&header, 1);
        PutU32(&header, 16);  // first face offset
        base = 16;
    }
    PutU32(&header, 0x4F54544F);  // OTTO
    PutU16(&header, 2);           // numTables
    PutU16(&header, 0);
    PutU16(&header, 0);
    PutU16(&header, 0);
    // 'head' record (dummy)
    header.insert(header.end(), {'h', 'e', 'a', 'd'});
    PutU32(&header, 0);
    PutU32(&header, 200);
    PutU32(&header, 54);
    // 'name' record
    header.insert(header.end(), {'n', 'a', 'm', 'e'});
    PutU32(&header, 0);
    PutU32(&header, name_offset);
    PutU32(&header, name_length);
    (void)base;
    return header;
}

static std::string ManualPickFromFile(const char* path) {
    FILE* fp = std::fopen(path, "rb");
    if (!fp) {
        return std::string();
    }
    std::vector<uint8_t> header(12 + 16 * 256);
    const size_t read = std::fread(header.data(), 1, header.size(), fp);
    std::string picked;
    uint32_t name_offset = 0;
    uint32_t name_length = 0;
    if (read >= 12 && SfntFindNameTable(header.data(), read, &name_offset, &name_length) &&
        name_length <= 512 * 1024) {
        std::vector<uint8_t> table(name_length);
        if (std::fseek(fp, static_cast<long>(name_offset), SEEK_SET) == 0 &&
            std::fread(table.data(), 1, table.size(), fp) == table.size()) {
            std::vector<SfntNameRecord> records;
            if (SfntParseNameTable(table.data(), table.size(), &records)) {
                picked = PickLocalizedFamilyName(records, "");
            }
        }
    }
    std::fclose(fp);
    return picked;
}

int main(int argc, char** argv) {
    // ---- 快取序列化/解析 ----
    {
        std::vector<FontListCacheEntry> entries = {
            {'V', "GenWanMin2TW-M.otf", 12345678, 1700000000, "源雲明體月"},
            {'V', "TaipeiSansTCBeta-Regular.ttf", 20659344, 1700000001, ""},
            {'E', "misans_40_2.ef", 9000000, 1700000002, "54"},
            {'E', "broken_40_2.ef", 10, 1700000003, "-1"},
        };
        const std::string text = SerializeFontListCache(entries);
        const std::vector<FontListCacheEntry> parsed = ParseFontListCache(text);
        Check("cache roundtrip count", parsed.size() == 4);
        const FontListCacheEntry* hit = FontListCacheFind(parsed, 'V', "GenWanMin2TW-M.otf", 12345678, 1700000000);
        Check("cache hit value", hit && hit->value == "源雲明體月");
        Check("cache miss on size change",
              FontListCacheFind(parsed, 'V', "GenWanMin2TW-M.otf", 999, 1700000000) == nullptr);
        Check("cache miss on mtime change",
              FontListCacheFind(parsed, 'V', "GenWanMin2TW-M.otf", 12345678, 42) == nullptr);
        Check("cache miss on kind", FontListCacheFind(parsed, 'E', "GenWanMin2TW-M.otf", 12345678, 1700000000) == nullptr);
        const FontListCacheEntry* empty_hit =
            FontListCacheFind(parsed, 'V', "TaipeiSansTCBeta-Regular.ttf", 20659344, 1700000001);
        Check("cache known-empty name hit", empty_hit && empty_hit->value.empty());
    }
    {
        // 損壞行跳過、可用行保留（損壞自動重建的基礎）。
        const std::string text =
            "garbage line\n"
            "v1\tV\tIansui-Regular.ttf\t100\t200\t芫荽\n"
            "v1\tX\tbad.ttf\t1\t2\tv\n"
            "v1\tE\tmisans_40_2.ef\tnotanumber\t2\t54\n"
            "v1\tE\tmisans_25_2.ef\t500\t600\t99999\n"
            "v1\tE\tpath/evil_40_2.ef\t1\t2\t54\n"
            "v2\tV\tfuture.ttf\t1\t2\tv\n"
            "\n";
        const std::vector<FontListCacheEntry> parsed = ParseFontListCache(text);
        Check("cache malformed lines skipped", parsed.size() == 1 && parsed[0].file == "Iansui-Regular.ttf");
    }
    {
        std::vector<FontListCacheEntry> entries = {{'V', "a.ttf", 1, 1, "old"}};
        FontListCacheUpsert(&entries, FontListCacheEntry{'V', "a.ttf", 2, 2, "new"});
        Check("cache upsert replaces", entries.size() == 1 && entries[0].value == "new" && entries[0].size == 2);
        FontListCacheUpsert(&entries, FontListCacheEntry{'E', "a.ttf", 3, 3, "40"});
        Check("cache upsert other kind adds", entries.size() == 2);
        FontListCacheUpsert(&entries, FontListCacheEntry{'V', "bad\tname.ttf", 1, 1, "x"});
        Check("cache upsert rejects tab filename", entries.size() == 2);
        FontListCachePrune(&entries, {FontListCacheSeenKey('E', "a.ttf")});
        Check("cache prune keeps seen only", entries.size() == 1 && entries[0].kind == 'E');
    }
    Check("cache parse empty", ParseFontListCache("").empty());
    Check("cache serialize empty", SerializeFontListCache({}).empty());

    // ---- SFNT name table 手工解析 ----
    {
        const std::vector<uint8_t> table = BuildNameTable();
        std::vector<SfntNameRecord> records;
        Check("name table parses", SfntParseNameTable(table.data(), table.size(), &records));
        Check("name table record count", records.size() == 2);
        Check("name table picks zh-TW 16", PickLocalizedFamilyName(records, "") == "源雲明體");
        std::vector<SfntNameRecord> truncated;
        Check("name table truncated rejected", !SfntParseNameTable(table.data(), 20, &truncated));
        // 字串區被截斷時該筆記錄跳過、其餘照常（不整表失敗）。
        std::vector<SfntNameRecord> partial;
        Check("name table partial strings tolerated",
              SfntParseNameTable(table.data(), table.size() - 8, &partial) && partial.size() == 1);
        Check("name table empty rejected", !SfntParseNameTable(table.data(), 0, &truncated));
        std::vector<uint8_t> bad_format = table;
        bad_format[1] = 9;  // format 9
        Check("name table bad format rejected", !SfntParseNameTable(bad_format.data(), bad_format.size(), &truncated));
    }
    {
        uint32_t offset = 0;
        uint32_t length = 0;
        const std::vector<uint8_t> header = BuildOffsetTable(4096, 128, false);
        Check("find name table", SfntFindNameTable(header.data(), header.size(), &offset, &length) &&
                                     offset == 4096 && length == 128);
        const std::vector<uint8_t> ttc = BuildOffsetTable(8192, 64, true);
        Check("find name table in ttc", SfntFindNameTable(ttc.data(), ttc.size(), &offset, &length) &&
                                           offset == 8192 && length == 64);
        std::vector<uint8_t> bad = header;
        bad[0] = 'X';
        Check("find name table bad version rejected", !SfntFindNameTable(bad.data(), bad.size(), &offset, &length));
        Check("find name table short header rejected", !SfntFindNameTable(header.data(), 20, &offset, &length));
    }

    // ---- 真實字型檔（選用參數） ----
    for (int i = 1; i < argc; ++i) {
        const std::string picked = ManualPickFromFile(argv[i]);
        std::printf("FONT %s -> %s\n", argv[i], picked.c_str());
        Check("manual pick non-empty for real font", !picked.empty());
    }

    std::printf("TOTAL pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
