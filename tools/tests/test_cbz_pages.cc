// Host test: g++ -std=c++17 -I main tools/tests/test_cbz_pages.cc -o /tmp/test_cbz_pages && /tmp/test_cbz_pages
#include <cstdio>
#include <string>
#include <vector>
#include "business/reader/cbz_pages.h"

static int g_pass = 0, g_fail = 0;
static void Check(const char* name, bool cond) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL %s\n", name);
    }
}

int main() {
    using namespace cbz_pages;
    auto pages = SelectPages({"10.jpg", "2.jpg", "1.jpg", "ComicInfo.xml", "__MACOSX/._1.jpg",
                              ".DS_Store", "manifest.json", "notes.txt", "sub/3.PNG", "sub/20.webp",
                              "cover.jpeg", "cover.jpg", "sub/Cover.JPG", "Thumbs.db",
                              "x/.hidden.jpg"});
    Check("filter count", pages.size() == 6);
    Check("natural 1<2<10", pages.size() >= 3 && pages[0] == "1.jpg" && pages[1] == "2.jpg");
    bool has10 = false, has_webp = false;
    for (auto& p : pages) {
        has10 = has10 || p == "10.jpg";
        has_webp = has_webp || p == "sub/20.webp";
    }
    Check("keeps 10", has10);
    Check("keeps webp page (honest error later)", has_webp);
    Check("natural cmp", NaturalCompare("p2", "p10") < 0 && NaturalCompare("p10", "p2") > 0);
    Check("natural zeros", NaturalCompare("001.jpg", "01.jpg") != 0);
    Check("natural case", NaturalCompare("A1.jpg", "a2.jpg") < 0);
    Check("manifest entry", IsManifestEntry("manifest.json") && IsManifestEntry("book/manifest.json") &&
                                !IsManifestEntry("manifest.json.bak"));
    auto m1 = ParseManifest(R"({"readingDirection":"rtl","pageCount":212})");
    Check("manifest rtl", m1.has_direction && m1.right_to_left && m1.page_count == 212);
    auto m2 = ParseManifest(R"({ "pageCount" : 5 , "readingDirection" : "ltr" })");
    Check("manifest ltr", m2.has_direction && !m2.right_to_left && m2.page_count == 5);
    auto m3 = ParseManifest(R"({"title":"x"})");
    Check("manifest none", !m3.has_direction && m3.page_count == 0);
    Check("empty select", SelectPages({"a.txt", "ComicInfo.xml"}).empty());
    // Server-normalized pack: cover.jpg duplicates 0001.jpg, must not count
    // as an extra page; first page (cover source) stays 0001.jpg.
    auto pack = SelectPages({"cover.jpg", "0002.jpg", "manifest.json", "0001.jpg"});
    Check("server pack cover excluded", pack.size() == 2 && pack[0] == "0001.jpg" &&
                                            pack[1] == "0002.jpg");
    Check("cover.jpg any depth/case", !IsPageImageEntry("cover.jpg") &&
                                          !IsPageImageEntry("book/COVER.JPG") &&
                                          IsPageImageEntry("cover.jpeg") &&
                                          IsPageImageEntry("mycover.jpg"));

    // v3 manifest: metadata + chapters（伺服器契約欄位順序：
    // 既有欄位 -> pageCount -> metadata/chapters 最後）。
    auto v3 = ParseManifest(
        R"({"format":"metalio-cbz","version":1,"readingDirection":"rtl",)"
        R"("sourceFormat":"pdf","convertParamsVersion":"v3-w1368-q85","pageCount":200,)"
        R"("metadata":{"title":"第一集","author":"作者甲","series":"系列名","number":"3","volume":2},)"
        R"("chapters":[{"title":"第一章","page":1,"depth":0},)"
        R"({"title":"第二章","page":40,"depth":1},{"title":"第三章","page":120,"depth":0}]})");
    Check("v3 direction/pageCount", v3.right_to_left && v3.page_count == 200);
    Check("v3 metadata", v3.metadata.title == "第一集" && v3.metadata.author == "作者甲" &&
                             v3.metadata.series == "系列名" && v3.metadata.number == "3" &&
                             v3.metadata.has_volume && v3.metadata.volume == 2);
    Check("v3 chapters", v3.chapters.size() == 3 && v3.chapters[1].title == "第二章" &&
                             v3.chapters[1].page == 40 && v3.chapters[1].depth == 1);

    // 污染回歸：章名/metadata 含舊欄位字樣不得污染 direction/pageCount，
    // 不論 chapters 在前或在後（手寫掃描，非子字串 find）。
    auto polluted = ParseManifest(
        R"({"chapters":[{"title":"readingDirection ltr pageCount 1","page":1,"depth":0}],)"
        R"("metadata":{"title":"pageCount 999 readingDirection"},)"
        R"("readingDirection":"rtl","pageCount":200})");
    Check("pollution chapters-first", polluted.right_to_left && polluted.page_count == 200 &&
                                          polluted.chapters.size() == 1);
    auto polluted2 = ParseManifest(
        R"({"readingDirection":"ltr","pageCount":30,)"
        R"("chapters":[{"title":"\"pageCount\":1,\"readingDirection\":\"rtl\"","page":2,"depth":0}]})");
    Check("pollution escaped title", !polluted2.right_to_left && polluted2.page_count == 30 &&
                                         polluted2.chapters.size() == 1 &&
                                         polluted2.chapters[0].page == 2);

    // 跳脫與 unicode：\" \\ \n \uXXXX surrogate pair。
    auto esc = ParseManifest(
        "{\"chapters\":[{\"title\":\"a\\\"b\\\\c\\nd\\u7b2c\\u4e00\\ud83d\\ude00\","
        "\"page\":3,\"depth\":0}]}");
    Check("escapes and unicode", esc.chapters.size() == 1 &&
                                     esc.chapters[0].title ==
                                         std::string("a\"b\\c d第一\xF0\x9F\x98\x80"));

    // clamp 與上限：page<1、depth>6、空章名跳過、number 數字寫法。
    auto clamped = ParseManifest(
        R"({"metadata":{"number":7,"volume":"4"},)"
        R"("chapters":[{"title":"","page":5,"depth":0},)"
        R"({"title":"x","page":0,"depth":99},{"title":"y","page":-3,"depth":-1}]})");
    Check("clamp page/depth, skip empty title",
          clamped.chapters.size() == 2 && clamped.chapters[0].page == 1 &&
              clamped.chapters[0].depth == 6 && clamped.chapters[1].page == 1 &&
              clamped.chapters[1].depth == 0);
    Check("number numeric, volume string",
          clamped.metadata.number == "7" && clamped.metadata.volume == 4);

    // 章名截斷於 UTF-8 邊界（192 bytes）：100 個三位元組字 -> 64 字。
    std::string long_title;
    for (int i = 0; i < 100; ++i) {
        long_title += "章";
    }
    auto truncated = ParseManifest("{\"chapters\":[{\"title\":\"" + long_title +
                                   "\",\"page\":1,\"depth\":0}]}");
    Check("title truncated utf8 boundary",
          truncated.chapters.size() == 1 && truncated.chapters[0].title.size() == 192);

    // chapters 上限 512。
    std::string many = "{\"chapters\":[";
    for (int i = 0; i < 600; ++i) {
        if (i) many += ",";
        many += "{\"title\":\"c" + std::to_string(i) + "\",\"page\":" +
                std::to_string(i + 1) + ",\"depth\":0}";
    }
    many += "]}";
    Check("chapters capped 512", ParseManifest(many).chapters.size() == 512);

    // 舊 manifest 相容：無 metadata/chapters 行為不變；損壞 JSON 不崩。
    Check("legacy manifest no chapters", m1.chapters.empty() && m1.metadata.title.empty());
    Check("malformed manifest tolerant",
          ParseManifest("{not json").chapters.empty() &&
              ParseManifest("").page_count == 0 &&
              ParseManifest(R"({"chapters":[{"title":"x","page":1})").chapters.empty());
    // 未知巢狀欄位跳過後仍解析後續欄位。
    auto nested = ParseManifest(
        R"({"extra":{"a":[1,{"b":"} ] \""},true,null]},"pageCount":9,)"
        R"("readingDirection":"rtl"})");
    Check("unknown nested skipped", nested.page_count == 9 && nested.right_to_left);

    // 目前頁所屬章節映射：首章前 -1、同頁取後者、未排序亦可。
    Check("toc index for page",
          TocIndexForPage({10, 40, 40, 120}, 5) == -1 &&
              TocIndexForPage({10, 40, 40, 120}, 10) == 0 &&
              TocIndexForPage({10, 40, 40, 120}, 40) == 2 &&
              TocIndexForPage({10, 40, 40, 120}, 200) == 3 &&
              TocIndexForPage({120, 10, 40}, 50) == 2 &&
              TocIndexForPage({}, 1) == -1);

    // metadata 組字：series+volume / series+number / title only / 附標題。
    Metadata meta;
    meta.series = "系列名";
    meta.volume = 2;
    meta.has_volume = true;
    Check("compose series volume",
          ComposeMetadataTitle(meta, "%s 第%d卷", "%s #%s") == "系列名 第2卷");
    meta.has_volume = false;
    meta.number = "3.5";
    Check("compose series number",
          ComposeMetadataTitle(meta, "%s 第%d卷", "%s #%s") == "系列名 #3.5");
    meta.title = "番外篇";
    Check("compose series number title",
          ComposeMetadataTitle(meta, "%s 第%d卷", "%s #%s") == "系列名 #3.5 番外篇");
    Metadata title_only;
    title_only.title = "書名";
    Check("compose title only",
          ComposeMetadataTitle(title_only, "%s 第%d卷", "%s #%s") == "書名");
    Check("compose empty", ComposeMetadataTitle(Metadata{}, "%s", "%s").empty());

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
