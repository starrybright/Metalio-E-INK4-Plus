// Host test for the Xiaozhi OTA URL helpers (validation, trim, effective
// endpoint selection, custom-server detection).
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -fsanitize=address,undefined
//       -o /tmp/test_xiaozhi_url tools/conversation/test_xiaozhi_url.cc
//   /tmp/test_xiaozhi_url
#include <cstdio>
#include <string>
#include "business/conversation/xiaozhi_url.h"

static int failures = 0;

static void Check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

static void CheckEq(const std::string& got, const std::string& expected, const char* what) {
    if (got != expected) {
        ++failures;
        std::printf("FAIL: %s: got=%s expected=%s\n", what, got.c_str(), expected.c_str());
    }
}

int main() {
    const std::string kDefault = kXiaozhiDefaultOtaUrl;

    // Trim
    CheckEq(XiaozhiOtaUrlTrim(""), "", "trim empty");
    CheckEq(XiaozhiOtaUrlTrim("  http://a/b  "), "http://a/b", "trim spaces");
    CheckEq(XiaozhiOtaUrlTrim("\t\r\nhttp://a/b\n"), "http://a/b", "trim tab/cr/lf");
    CheckEq(XiaozhiOtaUrlTrim("http://a/b"), "http://a/b", "trim no-op");
    CheckEq(XiaozhiOtaUrlTrim("   "), "", "trim all space");

    // Valid URLs
    Check(XiaozhiOtaUrlValid("https://api.tenclass.net/xiaozhi/ota/"), "valid cloud default");
    Check(XiaozhiOtaUrlValid("http://192.168.1.10:8003/xiaozhi/ota/"), "valid LAN self-hosted");
    Check(XiaozhiOtaUrlValid("http://192.168.1.10:8003/ota/"), "valid LAN python port");
    Check(XiaozhiOtaUrlValid("https://example.com"), "valid bare host");
    Check(XiaozhiOtaUrlValid("http://nas.local:8003/xiaozhi/ota/"), "valid hostname");
    Check(XiaozhiOtaUrlValid("HTTP://192.168.1.10:8003/xiaozhi/ota/"), "valid uppercase scheme");
    Check(XiaozhiOtaUrlValid("Https://Example.COM/xiaozhi/ota/"), "valid mixed-case scheme");
    Check(XiaozhiOtaUrlValid("http://10.0.0.5/xiaozhi/ota/?x=1"), "valid with query");

    // Invalid URLs
    Check(!XiaozhiOtaUrlValid(""), "invalid empty");
    Check(!XiaozhiOtaUrlValid("192.168.1.10:8003/xiaozhi/ota/"), "invalid missing scheme");
    Check(!XiaozhiOtaUrlValid("ftp://192.168.1.10/ota/"), "invalid ftp scheme");
    Check(!XiaozhiOtaUrlValid("ws://192.168.1.10:8000/xiaozhi/v1/"), "invalid ws scheme");
    Check(!XiaozhiOtaUrlValid("http://"), "invalid empty host");
    Check(!XiaozhiOtaUrlValid("http:///xiaozhi/ota/"), "invalid empty host with path");
    Check(!XiaozhiOtaUrlValid("http://192.168.1.10:8003/xiaozhi/ota/ "), "invalid trailing space untrimmed");
    Check(!XiaozhiOtaUrlValid("http://192.168.1.10:8003/xiaozhi ota/"), "invalid inner space");
    Check(!XiaozhiOtaUrlValid("http://192.168.1.10:8003/\txiaozhi/ota/"), "invalid tab");
    Check(!XiaozhiOtaUrlValid("http://192.168.1.10:8003/xiaozhi/ota/\x01"), "invalid control char");
    Check(!XiaozhiOtaUrlValid("http://\xe4\xb8\xad\xe6\x96\x87/xiaozhi/ota/"), "invalid non-ascii host");
    Check(!XiaozhiOtaUrlValid("http://a"), "invalid too short");
    Check(!XiaozhiOtaUrlValid("https://"), "invalid scheme only");

    // Length cap: 255 accepted, 256 rejected
    std::string max_url = "http://a/" + std::string(255 - 9, 'x');
    Check(max_url.size() == 255 && XiaozhiOtaUrlValid(max_url), "valid at 255 chars");
    std::string over_url = max_url + "x";
    Check(over_url.size() == 256 && !XiaozhiOtaUrlValid(over_url), "invalid at 256 chars");

    // Effective URL selection
    CheckEq(XiaozhiEffectiveOtaUrl(""), kDefault, "effective empty -> default");
    CheckEq(XiaozhiEffectiveOtaUrl("   "), kDefault, "effective blank -> default");
    CheckEq(XiaozhiEffectiveOtaUrl("not-a-url"), kDefault, "effective invalid -> default");
    CheckEq(XiaozhiEffectiveOtaUrl("http://192.168.1.10:8003/xiaozhi/ota/"),
            "http://192.168.1.10:8003/xiaozhi/ota/", "effective custom kept");
    CheckEq(XiaozhiEffectiveOtaUrl("  http://192.168.1.10:8003/xiaozhi/ota/  "),
            "http://192.168.1.10:8003/xiaozhi/ota/", "effective trims stored");
    CheckEq(XiaozhiEffectiveOtaUrl(kDefault), kDefault, "effective explicit default");

    // Custom detection
    Check(!XiaozhiOtaUrlIsCustom(""), "custom empty false");
    Check(!XiaozhiOtaUrlIsCustom(kDefault), "custom explicit default false");
    Check(!XiaozhiOtaUrlIsCustom("garbage"), "custom invalid false");
    Check(XiaozhiOtaUrlIsCustom("http://192.168.1.10:8003/xiaozhi/ota/"), "custom LAN true");
    Check(XiaozhiOtaUrlIsCustom("  http://192.168.1.10:8003/xiaozhi/ota/ "), "custom trims true");

    if (failures == 0) {
        std::printf("XIAOZHI_URL_HOST_TEST PASS\n");
        return 0;
    }
    std::printf("XIAOZHI_URL_HOST_TEST FAIL failures=%d\n", failures);
    return 1;
}
