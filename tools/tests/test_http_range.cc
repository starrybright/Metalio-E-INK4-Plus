// Host test: g++ -std=c++17 -I main tools/tests/test_http_range.cc -o /tmp/test_http_range && /tmp/test_http_range
#include <cstdio>
#include "infra/network/http/http_range.h"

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
    using namespace http_range;
    auto r1 = ParseContentRange("bytes 100-199/500");
    Check("basic", r1.valid && !r1.unsatisfiable && r1.start == 100 && r1.end == 199 && r1.total == 500);
    auto r2 = ParseContentRange("bytes */500");
    Check("unsatisfiable", r2.valid && r2.unsatisfiable && r2.total == 500);
    auto r3 = ParseContentRange("bytes 0-99/*");
    Check("star total", r3.valid && r3.total == 0 && r3.end == 99);
    Check("garbage", !ParseContentRange("nonsense").valid);
    Check("empty", !ParseContentRange("").valid);
    Check("reversed", !ParseContentRange("bytes 200-100/500").valid);
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
