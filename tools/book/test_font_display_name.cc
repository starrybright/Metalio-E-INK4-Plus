// Host tests for EF filename parsing/stepping and SFNT localized name picking (89.23).
// Build: g++ -std=c++17 -I main tools/book/test_font_display_name.cc -o /tmp/test_font_display_name
#include <cstdio>
#include <string>
#include <vector>
#include "ui/common/drawing/font/font_display_name.h"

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

static SfntNameRecord Rec(int platform, int encoding, int language, int name_id, const std::string& utf8) {
    SfntNameRecord record;
    record.platform = platform;
    record.encoding = encoding;
    record.language = language;
    record.name_id = name_id;
    record.utf8 = utf8;
    return record;
}

int main() {
    // ---- EF 檔名解析 ----
    {
        const EfNameParts p = ParseEfFileName("shseriftc-medium_45_2.ef");
        Check("parse serif 45", p.valid && p.family == "shseriftc-medium" && p.size == 45 && p.bpp == 2);
    }
    {
        const EfNameParts p = ParseEfFileName("/sd/metalio/e-ink/fonts/shsanstc-medium_20_2.ef");
        Check("parse with path", p.valid && p.family == "shsanstc-medium" && p.size == 20);
    }
    {
        const EfNameParts p = ParseEfFileName("font_misans_regular_25_2.ef");
        Check("parse multi-underscore family", p.valid && p.family == "font_misans_regular" && p.size == 25);
    }
    {
        const EfNameParts p = ParseEfFileName("misans_21_2.ef");
        Check("parse non-multiple-of-5 size", p.valid && p.size == 21);
    }
    {
        const EfNameParts p = ParseEfFileName("SHSERIFTC-Medium_40_2.EF");
        Check("parse uppercase ext", p.valid && p.size == 40);
    }
    Check("reject no underscore", !ParseEfFileName("plain.ef").valid);
    Check("reject one underscore", !ParseEfFileName("font_40.ef").valid);
    Check("reject non-numeric size", !ParseEfFileName("font_ab_2.ef").valid);
    Check("reject non-numeric bpp", !ParseEfFileName("font_40_x.ef").valid);
    Check("reject zero size", !ParseEfFileName("font_0_2.ef").valid);
    Check("reject wrong extension", !ParseEfFileName("font_40_2.ttf").valid);
    Check("reject empty family", !ParseEfFileName("_40_2.ef").valid);
    Check("reject empty", !ParseEfFileName("").valid);

    // ---- 名義字號與備援 ----
    Check("nominal from filename", EfNominalSize("shseriftc-medium_45_2.ef", 65) == 45);
    Check("nominal fallback to line height", EfNominalSize("broken.ef", 65) == 65);

    // ---- EF 卡片主標（檔名基底，不做中文對映） ----
    Check("base serif", EfDisplayBaseName("shseriftc-medium_45_2.ef") == "shseriftc-medium");
    Check("base sans", EfDisplayBaseName("shsanstc-medium_40_2.ef") == "shsanstc-medium");
    Check("base unknown family", EfDisplayBaseName("xiawuzhenkai_40_2.ef") == "xiawuzhenkai");
    Check("base legacy misans", EfDisplayBaseName("font_misans_regular_25_2.ef") == "font_misans_regular");
    Check("base unparseable stem", EfDisplayBaseName("custom.ef") == "custom");
    Check("base with path", EfDisplayBaseName("/sd/fonts/shseriftc-medium_40_2.ef") == "shseriftc-medium");

    // ---- 同族步進（以下標） ----
    const std::vector<std::string> files = {
        "shseriftc-medium_20_2.ef", "shsanstc-medium_20_2.ef", "shseriftc-medium_25_2.ef",
        "shseriftc-medium_40_2.ef", "shsanstc-medium_40_2.ef", "shseriftc-medium_45_2.ef",
        "shseriftc-medium_50_2.ef", "SourceHanSerifTC-Medium.otf", "broken.ef",
    };
    Check("step down 45->40", EfStepTargetIndex(files, 5, -1) == 3);
    Check("step up 40->45", EfStepTargetIndex(files, 3, 1) == 5);
    Check("step down 40->25 skips other family", EfStepTargetIndex(files, 3, -1) == 2);
    Check("step up at max boundary", EfStepTargetIndex(files, 6, 1) == -1);
    Check("step down at min boundary", EfStepTargetIndex(files, 0, -1) == -1);
    Check("step sans family only", EfStepTargetIndex(files, 1, 1) == 4);
    Check("step from otf invalid", EfStepTargetIndex(files, 7, 1) == -1);
    Check("step from broken invalid", EfStepTargetIndex(files, 8, -1) == -1);
    Check("step direction zero", EfStepTargetIndex(files, 3, 0) == -1);
    Check("step index out of range", EfStepTargetIndex(files, 99, 1) == -1);
    {
        const std::vector<std::string> single = {"only_40_2.ef", "other_40_2.ef"};
        Check("single-size family no step", EfStepTargetIndex(single, 0, 1) == -1 &&
                                                 EfStepTargetIndex(single, 0, -1) == -1);
    }
    {
        const std::vector<EfFamilyEntry> entries = EfFamilyEntries(files, 3);
        Check("family entries sorted", entries.size() == 5 && entries[0].size == 20 && entries[4].size == 50);
    }

    // ---- 以字號值步進（數值列） ----
    Check("size step down", EfStepTargetSize({20, 25, 30, 35, 40, 45, 50}, 45, -1) == 40);
    Check("size step up", EfStepTargetSize({50, 20, 40, 40, 25}, 25, 1) == 40);
    Check("size step boundary up", EfStepTargetSize({20, 40}, 40, 1) == -1);
    Check("size step boundary down", EfStepTargetSize({20, 40}, 20, -1) == -1);
    Check("size step empty", EfStepTargetSize({}, 40, 1) == -1);
    Check("size step irregular sizes", EfStepTargetSize({21, 33, 47}, 33, 1) == 47);

    // ---- UTF-16BE 解碼 ----
    {
        // 「思源宋體」 U+601D U+6E90 U+5B8B U+9AD4
        const uint8_t data[] = {0x60, 0x1D, 0x6E, 0x90, 0x5B, 0x8B, 0x9A, 0xD4};
        Check("utf16be zh-tw", Utf16BeToUtf8(data, sizeof(data)) == "思源宋體");
    }
    {
        const uint8_t data[] = {0x00, 'A', 0x00, 0x00, 0x00, 'B'};
        Check("utf16be stops at NUL", Utf16BeToUtf8(data, sizeof(data)) == "A");
    }
    {
        // U+20BB7 𠮷 surrogate pair D842 DFB7
        const uint8_t data[] = {0xD8, 0x42, 0xDF, 0xB7};
        Check("utf16be surrogate pair", Utf16BeToUtf8(data, sizeof(data)) == "𠮷");
    }
    {
        const uint8_t data[] = {0xD8, 0x42, 0x00, 'A'};
        Check("utf16be lone surrogate replaced", Utf16BeToUtf8(data, sizeof(data)) == "\xEF\xBF\xBD" "A");
    }
    {
        const uint8_t data[] = {0x00, 'A', 0x12};
        Check("utf16be odd trailing byte ignored", Utf16BeToUtf8(data, sizeof(data)) == "A");
    }

    // ---- 記錄解碼 ----
    {
        const uint8_t data[] = {0x60, 0x1D, 0x6E, 0x90};
        SfntNameRecord out;
        Check("decode MS unicode", DecodeSfntNameRecord(3, 1, 0x0404, 16, data, sizeof(data), &out) &&
                                        out.utf8 == "思源" && out.language == 0x0404);
    }
    {
        const uint8_t data[] = {'T', 'a', 'i', 'p', 'e', 'i'};
        SfntNameRecord out;
        Check("decode Mac ASCII", DecodeSfntNameRecord(1, 0, 0, 1, data, sizeof(data), &out) &&
                                       out.utf8 == "Taipei");
    }
    {
        const uint8_t data[] = {'A', 0x8E};
        SfntNameRecord out;
        Check("decode Mac high byte skipped", !DecodeSfntNameRecord(1, 0, 0, 1, data, sizeof(data), &out));
    }
    {
        const uint8_t data[] = {0x00, 'A'};
        SfntNameRecord out;
        Check("decode unsupported platform skipped", !DecodeSfntNameRecord(2, 0, 0, 1, data, sizeof(data), &out));
        Check("decode MS symbol encoding skipped", !DecodeSfntNameRecord(3, 0, 0x0404, 1, data, sizeof(data), &out));
    }

    // ---- 可顯示檢查 ----
    Check("displayable zh", IsDisplayableFontName("思源宋體"));
    Check("displayable ascii", IsDisplayableFontName("Source Han Serif TC"));
    Check("reject empty", !IsDisplayableFontName(""));
    Check("reject spaces only", !IsDisplayableFontName("   "));
    Check("reject control char", !IsDisplayableFontName(std::string("A\x01" "B")));
    Check("reject invalid utf8", !IsDisplayableFontName(std::string("\xFF\xFE")));
    Check("reject overlong", !IsDisplayableFontName(std::string(97, 'A')));

    // ---- 名稱挑選優先序 ----
    {
        const std::vector<SfntNameRecord> records = {
            Rec(3, 1, 0x0409, 1, "Source Han Serif TC"),
            Rec(3, 1, 0x0404, 1, "思源宋體"),
            Rec(3, 1, 0x0404, 16, "思源宋體 TC"),
        };
        Check("pick zh-TW nameID16 first", PickLocalizedFamilyName(records, "Face") == "思源宋體 TC");
    }
    {
        const std::vector<SfntNameRecord> records = {
            Rec(3, 1, 0x0409, 16, "Source Han Serif TC"),
            Rec(3, 1, 0x0404, 1, "思源宋體"),
        };
        Check("pick zh-TW nameID1 over en 16", PickLocalizedFamilyName(records, "Face") == "思源宋體");
    }
    {
        const std::vector<SfntNameRecord> records = {
            Rec(3, 1, 0x0804, 1, "思源宋体"),
            Rec(3, 1, 0x0409, 1, "Source Han Serif SC"),
        };
        Check("pick other Chinese before English", PickLocalizedFamilyName(records, "Face") == "思源宋体");
    }
    {
        const std::vector<SfntNameRecord> records = {
            Rec(1, 0, 19, 1, "MacTW"),
            Rec(3, 1, 0x0804, 16, "简体名"),
        };
        Check("pick Mac zh-TW over zh-CN", PickLocalizedFamilyName(records, "Face") == "MacTW");
    }
    {
        const std::vector<SfntNameRecord> records = {
            Rec(3, 1, 0x0409, 16, "Preferred EN"),
            Rec(3, 1, 0x0409, 1, "Family EN"),
        };
        Check("pick any-language 16 before 1", PickLocalizedFamilyName(records, "Face") == "Preferred EN");
    }
    {
        const std::vector<SfntNameRecord> records = {
            Rec(3, 1, 0x0404, 16, std::string("\x01")),
            Rec(3, 1, 0x0404, 1, "思源宋體"),
        };
        Check("skip undisplayable candidate", PickLocalizedFamilyName(records, "Face") == "思源宋體");
    }
    {
        const std::vector<SfntNameRecord> records = {
            Rec(3, 1, 0x0404, 16, "  思源宋體  "),
        };
        Check("trim candidate", PickLocalizedFamilyName(records, "Face") == "思源宋體");
    }
    Check("fallback face family", PickLocalizedFamilyName({}, "Taipei Sans TC") == "Taipei Sans TC");
    Check("fallback empty when face invalid", PickLocalizedFamilyName({}, std::string("\x01")).empty());
    Check("fallback empty when nothing", PickLocalizedFamilyName({}, "").empty());

    // ---- 原廠備用長名去重（89.24）----
    Check("factory alt duplicate hidden when misans25 present",
          IsFactoryAltDuplicate("font_misans_regular_25_2.ef", true));
    Check("factory alt kept when misans25 absent",
          !IsFactoryAltDuplicate("font_misans_regular_25_2.ef", false));
    Check("factory alt duplicate case-insensitive",
          IsFactoryAltDuplicate("FONT_MISANS_REGULAR_25_2.EF", true));
    Check("factory alt duplicate with path",
          IsFactoryAltDuplicate("/sd/metalio/e-ink/fonts/font_misans_regular_25_2.ef", true));
    Check("misans25 itself not duplicate", !IsFactoryAltDuplicate("misans_25_2.ef", true));
    Check("other size not duplicate", !IsFactoryAltDuplicate("font_misans_regular_40_2.ef", true));

    std::printf("TOTAL: %d pass, %d fail\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
