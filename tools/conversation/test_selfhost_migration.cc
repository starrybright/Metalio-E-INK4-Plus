// Host test for the Xiaozhi Self-hosted provider migration decision and
// self-hosted OTA URL selection (2.0.89.7).
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -fsanitize=address,undefined
//       -o /tmp/test_selfhost_migration tools/conversation/test_selfhost_migration.cc
//   /tmp/test_selfhost_migration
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
    const std::string kSelfhost = "https://xz.example.com/xiaozhi/ota/";
    const std::string kLan = "http://192.168.1.10:8003/xiaozhi/ota/";

    // Migration: Xiaozhi + custom URL migrates once.
    Check(SelfhostMigrationNeeded(kProviderXiaozhi, kSelfhost, false), "migrate xiaozhi+custom");
    Check(SelfhostMigrationNeeded(kProviderXiaozhi, kLan, false), "migrate xiaozhi+lan");
    Check(SelfhostMigrationNeeded(kProviderXiaozhi, "  " + kSelfhost + "  ", false), "migrate trims url");

    // Migration: official cloud never migrates.
    Check(!SelfhostMigrationNeeded(kProviderXiaozhi, "", false), "no migrate empty url");
    Check(!SelfhostMigrationNeeded(kProviderXiaozhi, kXiaozhiDefaultOtaUrl, false), "no migrate official url");
    Check(!SelfhostMigrationNeeded(kProviderXiaozhi, "not-a-url", false), "no migrate invalid url");

    // Migration: other providers never migrate, even with a custom xz URL stored.
    Check(!SelfhostMigrationNeeded(kProviderBaiwen, kSelfhost, false), "no migrate baiwen");
    Check(!SelfhostMigrationNeeded(kProviderYunxin, kSelfhost, false), "no migrate yunxin");
    Check(!SelfhostMigrationNeeded(kProviderXiaozhiSelfhost, kSelfhost, false), "no migrate already selfhost");

    // Migration: runs once; a user switching back to Xiaozhi is not re-migrated.
    Check(!SelfhostMigrationNeeded(kProviderXiaozhi, kSelfhost, true), "no re-migrate after flag");

    // URL selection: sh wins when valid; otherwise legacy xz passes through.
    CheckEq(SelfhostStoredOtaUrl(kSelfhost, kLan), kSelfhost, "sh preferred over xz");
    CheckEq(SelfhostStoredOtaUrl("  " + kSelfhost + " ", kLan), kSelfhost, "sh trimmed");
    CheckEq(SelfhostStoredOtaUrl("", kLan), kLan, "empty sh falls back to xz");
    CheckEq(SelfhostStoredOtaUrl("garbage", kLan), kLan, "invalid sh falls back to xz");
    CheckEq(SelfhostStoredOtaUrl("", ""), "", "both empty");
    CheckEq(SelfhostStoredOtaUrl(kXiaozhiDefaultOtaUrl, kLan), kXiaozhiDefaultOtaUrl,
            "explicit official sh value kept");

    if (failures == 0) {
        std::printf("ALL PASS\n");
        return 0;
    }
    std::printf("%d FAILURES\n", failures);
    return 1;
}
