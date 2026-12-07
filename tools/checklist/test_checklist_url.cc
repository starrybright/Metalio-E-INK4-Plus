// Host test for the self-hosted checklist API URL derivation helpers.
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -fsanitize=address,undefined
//       -o /tmp/test_checklist_url tools/checklist/test_checklist_url.cc
//   /tmp/test_checklist_url
#include <cstdio>
#include <string>
#include "business/checklist/checklist_url.h"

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
    // Origin extraction
    CheckEq(ChecklistOriginFromUrl("https://xz.example.com/xiaozhi/ota/"), "https://xz.example.com", "origin https");
    CheckEq(ChecklistOriginFromUrl("http://192.168.1.10:8003/xiaozhi/ota/"), "http://192.168.1.10:8003",
            "origin with port");
    CheckEq(ChecklistOriginFromUrl("https://example.com"), "https://example.com", "origin bare host");
    CheckEq(ChecklistOriginFromUrl("https://example.com?x=1"), "https://example.com", "origin query");
    CheckEq(ChecklistOriginFromUrl(""), "", "origin empty");
    CheckEq(ChecklistOriginFromUrl("example.com/xiaozhi/ota/"), "", "origin missing scheme");
    CheckEq(ChecklistOriginFromUrl("https:///xiaozhi/ota/"), "", "origin empty host");
    CheckEq(ChecklistOriginFromUrl("https://"), "", "origin scheme only");

    // Base derivation from stored Xiaozhi OTA URL
    CheckEq(ChecklistBaseUrlFromXiaozhiOtaUrl("https://xz-58jqye.msdo.app/xiaozhi/ota/"),
            "https://xz-58jqye.msdo.app/checklist", "base from tunnel URL");
    CheckEq(ChecklistBaseUrlFromXiaozhiOtaUrl("  https://xz.example.com/xiaozhi/ota/  "),
            "https://xz.example.com/checklist", "base trims stored URL");
    CheckEq(ChecklistBaseUrlFromXiaozhiOtaUrl("http://192.168.1.10:8003/xiaozhi/ota/"),
            "http://192.168.1.10:8003/checklist", "base from LAN URL");
    CheckEq(ChecklistBaseUrlFromXiaozhiOtaUrl(""), "", "base empty when unset");
    CheckEq(ChecklistBaseUrlFromXiaozhiOtaUrl("https://api.tenclass.net/xiaozhi/ota/"), "",
            "base empty for official cloud");
    CheckEq(ChecklistBaseUrlFromXiaozhiOtaUrl("not-a-url"), "", "base empty for invalid stored value");
    CheckEq(ChecklistBaseUrlFromXiaozhiOtaUrl("ftp://example.com/ota/"), "", "base empty for invalid scheme");

    // Endpoint builders
    const std::string base = "https://xz.example.com/checklist";
    CheckEq(ChecklistItemsAllUrl(base), base + "/items/all?v=2", "items all URL v2");
    CheckEq(ChecklistItemsCreateUrl(base), base + "/items", "items create URL");
    CheckEq(ChecklistItemUrl(base, "abc-123"), base + "/items/abc-123", "item URL");
    CheckEq(ChecklistItemCompleteUrl(base, "abc-123"), base + "/items/abc-123/complete", "item complete URL");
    CheckEq(ChecklistItemsAllUrl(""), "", "items all URL empty base");
    CheckEq(ChecklistItemUrl(base, ""), "", "item URL empty id");
    CheckEq(ChecklistItemUrl(base, "../etc"), "", "item URL rejects path traversal id");
    CheckEq(ChecklistItemUrl(base, "a/b"), "", "item URL rejects slash id");
    CheckEq(ChecklistItemCompleteUrl(base, "a b"), "", "complete URL rejects space id");

    // ID validation
    Check(ChecklistIdValid("550e8400e29b41d4a716446655440000"), "id uuid hex valid");
    Check(ChecklistIdValid("a_B-9"), "id mixed valid");
    Check(!ChecklistIdValid(""), "id empty invalid");
    Check(!ChecklistIdValid(std::string(48, 'a')), "id too long invalid");
    Check(ChecklistIdValid(std::string(47, 'a')), "id max length valid");
    Check(!ChecklistIdValid("a.b"), "id dot invalid");
    Check(!ChecklistIdValid("a%2fb"), "id percent invalid");

    if (failures == 0) {
        std::printf("ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURES\n", failures);
    return 1;
}
