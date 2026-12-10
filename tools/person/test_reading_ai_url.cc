// Host tests for reading-AI API URL derivation (P1).
// Build: g++ -std=c++17 -I main tools/person/test_reading_ai_url.cc -o /tmp/test_reading_ai_url
#include <cstdio>
#include <string>
#include "business/conversation/reading_ai_url.h"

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

int main() {
    const std::string ota = "https://xz-58jqye.msdo.app/xiaozhi/ota/";
    const std::string base = ReadingAiBaseUrlFromXiaozhiOtaUrl(ota);
    Check("base derived", base == "https://xz-58jqye.msdo.app/mcp");
    Check("empty ota not configured", ReadingAiBaseUrlFromXiaozhiOtaUrl("").empty());
    Check("garbage ota not configured", ReadingAiBaseUrlFromXiaozhiOtaUrl("not-a-url").empty());
    Check("official ota not configured",
          ReadingAiBaseUrlFromXiaozhiOtaUrl("https://api.tenclass.net/xiaozhi/ota/").empty());

    Check("text url", ReadingAiTextUrl(base) == "https://xz-58jqye.msdo.app/mcp/text/explain");
    Check("text url empty base", ReadingAiTextUrl("").empty());
    Check("context url", ReadingAiContextUrl(base) == "https://xz-58jqye.msdo.app/mcp/reading-context");
    Check("context url empty base", ReadingAiContextUrl("").empty());

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
