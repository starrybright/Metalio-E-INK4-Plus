// Host tests for firmware version parsing/comparison and push-URL
// target-version extraction (89.2 push dialog wording fix).
//
// Build & run (from repo root):
//   g++ -std=c++17 -I main -fsanitize=address,undefined
//       -o /tmp/test_firmware_version tools/ota/test_firmware_version.cc
//   /tmp/test_firmware_version
#include <cstdio>
#include <string>

#include "sysmgmt/update/firmware_version.h"

static int failures = 0;

static void Check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    } else {
        std::printf("ok: %s\n", what);
    }
}

static void CheckExtract(const std::string& url, bool expect_ok, const std::string& expect_version,
                         const char* what) {
    std::string version = "untouched";
    const bool ok = ExtractVersionFromFirmwareUrl(url, version);
    Check(ok == expect_ok && (!expect_ok || version == expect_version), what);
}

static void CheckNewer(const std::string& current, const std::string& next, bool expect_valid,
                       bool expect_newer, const char* what) {
    bool newer = false;
    const bool valid = FirmwareVersionIsNewer(current, next, newer);
    Check(valid == expect_valid && (!expect_valid || newer == expect_newer), what);
}

static void CheckNewerOrEqual(const std::string& current, const std::string& next, bool expect_valid,
                              bool expect_allowed, const char* what) {
    bool allowed = false;
    const bool valid = FirmwareVersionIsNewerOrEqual(current, next, allowed);
    Check(valid == expect_valid && (!expect_valid || allowed == expect_allowed), what);
}

int main() {
    // Push URL target-version extraction ({model}_{version}.bin convention).
    CheckExtract("https://xz-58jqye.msdo.app/firmware/metalio-e-ink4-plus-global_2.0.89.2.bin",
                 true, "2.0.89.2", "extract server url version");
    CheckExtract("http://192.168.68.67:8003/bin/metalio-e-ink4-plus-global_2.0.86.5.bin?token=x",
                 true, "2.0.86.5", "extract strips query");
    CheckExtract("https://example.com/a/b/model_1.2.3.4.bin#frag", true, "1.2.3.4",
                 "extract strips fragment");
    CheckExtract("metalio-e-ink4-plus-global_2.0.89.1.bin", true, "2.0.89.1",
                 "extract bare filename");
    CheckExtract("https://example.com/firmware.bin", false, "", "reject no underscore");
    CheckExtract("https://example.com/model_latest.bin", false, "", "reject non-numeric version");
    CheckExtract("https://example.com/model_2.0.x.bin", false, "", "reject bad segment");
    CheckExtract("https://example.com/model_2.0.89.2.zip", false, "", "reject non-bin suffix");
    CheckExtract("https://example.com/model_.bin", false, "", "reject empty version");
    CheckExtract("", false, "", "reject empty url");
    CheckExtract("https://example.com/model_2.0.89.2.BIN", false, "", "reject uppercase suffix");

    // Version validity / comparison (existing rules preserved).
    Check(IsValidFirmwareVersion("2.0.89.2"), "valid 2.0.89.2");
    Check(!IsValidFirmwareVersion("2.0.89."), "invalid trailing dot");
    Check(!IsValidFirmwareVersion(""), "invalid empty");
    CheckNewer("2.0.89.1", "2.0.89.2", true, true, "89.2 newer than 89.1");
    CheckNewer("2.0.89.2", "2.0.89.1", true, false, "89.1 not newer than 89.2");
    CheckNewer("2.0.89", "2.0.89.1", true, true, "more segments is newer");
    CheckNewer("2.0.89.1", "2.0.89.1", true, false, "equal not newer");
    CheckNewer("2.0.86.5", "2.0.89.1", true, true, "89.1 newer than 86.5");
    CheckNewer("bad", "2.0.89.1", false, false, "invalid current rejected");

    // SD manual check: same version allowed, older blocked.
    CheckNewerOrEqual("2.0.90.7", "2.0.90.7", true, true, "equal allowed for SD reinstall");
    CheckNewerOrEqual("2.0.90.7", "2.0.90.8", true, true, "newer allowed");
    CheckNewerOrEqual("2.0.90.7", "2.0.90.6", true, false, "older blocked");
    CheckNewerOrEqual("2.0.90.7.1", "2.0.90.7", true, false, "fewer segments is older, blocked");
    CheckNewerOrEqual("2.0.90.7", "2.0.90.7.1", true, true, "more segments allowed");
    CheckNewerOrEqual("2.0.90.7", "bad", false, false, "invalid SD version rejected");

    std::printf("test_firmware_version: %s (%d failures)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
