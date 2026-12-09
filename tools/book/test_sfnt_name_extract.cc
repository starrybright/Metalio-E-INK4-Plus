// Host verification for SFNT localized family-name extraction (89.23).
// Uses the same decode/pick logic as the firmware (book_font_display_name.h)
// with host FreeType against real font files passed on the command line.
// Build: g++ -std=c++17 -I main $(pkg-config --cflags freetype2) \
//          tools/book/test_sfnt_name_extract.cc -o /tmp/test_sfnt_name_extract $(pkg-config --libs freetype2)
// Run:   /tmp/test_sfnt_name_extract <font.ttf|font.otf> [...]
#include <cstdio>
#include <string>
#include <vector>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SFNT_NAMES_H
#include "ui/common/drawing/font/font_display_name.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <font> [...]\n", argv[0]);
        return 2;
    }
    FT_Library library = nullptr;
    if (FT_Init_FreeType(&library) != 0) {
        std::fprintf(stderr, "FT_Init_FreeType failed\n");
        return 1;
    }
    int failures = 0;
    for (int i = 1; i < argc; ++i) {
        const char* path = argv[i];
        FT_Face face = nullptr;
        const FT_Error error = FT_New_Face(library, path, 0, &face);
        if (error != 0 || !face) {
            std::printf("FAIL: %s (FT_New_Face error %d)\n", path, static_cast<int>(error));
            ++failures;
            continue;
        }
        std::vector<SfntNameRecord> records;
        const FT_UInt count = FT_Get_Sfnt_Name_Count(face);
        for (FT_UInt n = 0; n < count; ++n) {
            FT_SfntName name{};
            if (FT_Get_Sfnt_Name(face, n, &name) != 0) {
                continue;
            }
            SfntNameRecord record;
            if (DecodeSfntNameRecord(name.platform_id, name.encoding_id, name.language_id, name.name_id,
                                     name.string, name.string_len, &record)) {
                records.push_back(record);
            }
        }
        const std::string face_family = face->family_name ? face->family_name : "";
        const std::string picked = PickLocalizedFamilyName(records, face_family);
        std::printf("%s\n  face family_name: %s\n  records decoded: %zu/%u\n  picked: %s\n", path,
                    face_family.c_str(), records.size(), count, picked.c_str());
        if (picked.empty()) {
            std::printf("FAIL: %s (no displayable name picked)\n", path);
            ++failures;
        }
        FT_Done_Face(face);
    }
    FT_Done_FreeType(library);
    return failures == 0 ? 0 : 1;
}
