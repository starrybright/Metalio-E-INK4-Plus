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
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
