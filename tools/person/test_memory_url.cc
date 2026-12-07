// Host tests for memory API URL derivation (phase 3).
// Build: g++ -std=c++17 -I main tools/person/test_memory_url.cc -o /tmp/test_memory_url
#include <cstdio>
#include <string>
#include "business/conversation/memory_url.h"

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
    const std::string base = MemoryBaseUrlFromXiaozhiOtaUrl(ota);
    Check("base derived", base == "https://xz-58jqye.msdo.app/memory");
    Check("empty ota not configured", MemoryBaseUrlFromXiaozhiOtaUrl("").empty());
    Check("garbage ota not configured", MemoryBaseUrlFromXiaozhiOtaUrl("not-a-url").empty());

    Check("get url", MemoryGetUrl(base, "p1") == "https://xz-58jqye.msdo.app/memory/get?person_id=p1");
    Check("get url guest id valid", MemoryGetUrl(base, "guest") == base + "/get?person_id=guest");
    Check("get url rejects injection", MemoryGetUrl(base, "p1&x=1").empty());
    Check("get url rejects slash", MemoryGetUrl(base, "../p1").empty());
    Check("get url rejects empty id", MemoryGetUrl(base, "").empty());
    Check("get url rejects long id", MemoryGetUrl(base, std::string(33, 'a')).empty());
    Check("get url empty base", MemoryGetUrl("", "p1").empty());

    Check("list url", MemoryListUrl(base) == base + "/list");
    Check("list url empty base", MemoryListUrl("").empty());
    Check("clear url", MemoryClearUrl(base) == base + "/clear");
    Check("clear url empty base", MemoryClearUrl("").empty());

    Check("person id valid p12", MemoryPersonIdValid("p12"));
    Check("person id rejects space", !MemoryPersonIdValid("p 1"));
    Check("person id rejects quote", !MemoryPersonIdValid("p\"1"));

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
