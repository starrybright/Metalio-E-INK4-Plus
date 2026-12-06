// Host test for the self-hosted Drive proxy URL derivation helpers.
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -fsanitize=address,undefined
//       -o /tmp/test_drive_url tools/drive/test_drive_url.cc
//   /tmp/test_drive_url
#include <cstdio>
#include <string>
#include "business/cloud/drive_url.h"

static int failures = 0;

static void CheckEq(const std::string& got, const std::string& expected, const char* what) {
    if (got != expected) {
        ++failures;
        std::printf("FAIL: %s: got=%s expected=%s\n", what, got.c_str(), expected.c_str());
    }
}

int main() {
    // Origin extraction
    CheckEq(DriveOriginFromUrl("https://xz.example.com/xiaozhi/ota/"), "https://xz.example.com", "origin https");
    CheckEq(DriveOriginFromUrl("http://192.168.1.10:8003/xiaozhi/ota/"), "http://192.168.1.10:8003",
            "origin with port");
    CheckEq(DriveOriginFromUrl("https://example.com"), "https://example.com", "origin bare host");
    CheckEq(DriveOriginFromUrl(""), "", "origin empty");
    CheckEq(DriveOriginFromUrl("example.com/xiaozhi/ota/"), "", "origin missing scheme");
    CheckEq(DriveOriginFromUrl("https:///xiaozhi/ota/"), "", "origin empty host");

    // Base derivation from stored Xiaozhi OTA URL
    CheckEq(DriveBaseUrlFromXiaozhiOtaUrl("https://xz-58jqye.msdo.app/xiaozhi/ota/"),
            "https://xz-58jqye.msdo.app/drive", "base tunnel host");
    CheckEq(DriveBaseUrlFromXiaozhiOtaUrl("https://xz-58jqye.msdo.app/xiaozhi/ota"),
            "https://xz-58jqye.msdo.app/drive", "base no trailing slash");
    CheckEq(DriveBaseUrlFromXiaozhiOtaUrl(""), "", "base unset");
    CheckEq(DriveBaseUrlFromXiaozhiOtaUrl("https://api.tenclass.net/xiaozhi/ota/"), "", "base official cloud");

    // List URL
    CheckEq(DriveListUrl("https://xz-58jqye.msdo.app/drive"), "https://xz-58jqye.msdo.app/drive/list", "list url");
    CheckEq(DriveListUrl(""), "", "list url empty base");

    if (failures == 0) {
        std::printf("all drive_url tests passed\n");
        return 0;
    }
    std::printf("%d failures\n", failures);
    return 1;
}
