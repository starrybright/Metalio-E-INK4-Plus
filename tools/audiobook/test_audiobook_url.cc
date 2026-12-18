// Host test for the self-hosted audiobook API URL derivation helpers.
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -fsanitize=address,undefined
//       -o /tmp/test_audiobook_url tools/audiobook/test_audiobook_url.cc
//   /tmp/test_audiobook_url
#include <cstdio>
#include <string>
#include "business/audiobook/audiobook_url.h"

static int failures = 0;

static void CheckEq(const std::string& got, const std::string& expected, const char* what) {
    if (got != expected) {
        ++failures;
        std::printf("FAIL: %s: got=%s expected=%s\n", what, got.c_str(), expected.c_str());
    }
}

int main() {
    // Base derivation from stored Xiaozhi OTA URL
    CheckEq(AudiobookBaseUrlFromXiaozhiOtaUrl("https://xz.example.com/xiaozhi/ota/"),
            "https://xz.example.com/audiobook", "base https");
    CheckEq(AudiobookBaseUrlFromXiaozhiOtaUrl("http://192.168.1.10:8003/xiaozhi/ota/"),
            "http://192.168.1.10:8003/audiobook", "base http with port");
    CheckEq(AudiobookBaseUrlFromXiaozhiOtaUrl("  https://xz.example.com/xiaozhi/ota/  "),
            "https://xz.example.com/audiobook", "base trimmed");
    CheckEq(AudiobookBaseUrlFromXiaozhiOtaUrl(""), "", "base empty (not configured)");
    CheckEq(AudiobookBaseUrlFromXiaozhiOtaUrl("https://api.tenclass.net/xiaozhi/ota/"), "",
            "base official cloud is not selfhost");
    CheckEq(AudiobookBaseUrlFromXiaozhiOtaUrl("not a url"), "", "base invalid");
    CheckEq(AudiobookBaseUrlFromXiaozhiOtaUrl("ftp://xz.example.com/xiaozhi/ota/"), "", "base bad scheme");

    // Endpoint paths
    const std::string base = AudiobookBaseUrlFromXiaozhiOtaUrl("https://xz.example.com/xiaozhi/ota/");
    CheckEq(AudiobookVoicesUrl(base), "https://xz.example.com/audiobook/voices", "voices url");
    CheckEq(AudiobookPreviewUrl(base), "https://xz.example.com/audiobook/preview", "preview url");
    CheckEq(AudiobookWsUrl(base), "wss://xz.example.com/audiobook/ws", "ws url https->wss");
    CheckEq(AudiobookWsUrl("http://192.168.1.10:8003/audiobook"), "ws://192.168.1.10:8003/audiobook/ws",
            "ws url http->ws");
    CheckEq(AudiobookWsUrl("HTTPS://xz.example.com/audiobook"), "wss://xz.example.com/audiobook/ws",
            "ws url scheme case-insensitive");

    // Empty base propagates
    CheckEq(AudiobookVoicesUrl(""), "", "voices empty base");
    CheckEq(AudiobookPreviewUrl(""), "", "preview empty base");
    CheckEq(AudiobookWsUrl(""), "", "ws empty base");
    CheckEq(AudiobookWsUrl("ftp://xz.example.com/audiobook"), "", "ws unknown scheme");

    if (failures == 0) {
        std::printf("all audiobook url tests passed\n");
    }
    return failures == 0 ? 0 : 1;
}
