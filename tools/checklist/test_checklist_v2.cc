// Host test for checklist v2 (Google events UI): parse, sort, counts,
// readonly guard, stale flag, end_time payload passthrough.
//
// Build & run (from repo root; cJSON from managed_components):
//   g++ -std=c++17 -I main -I managed_components/espressif__cjson/cJSON \
//       -fsanitize=address,undefined -o /tmp/test_checklist_v2 \
//       tools/checklist/test_checklist_v2.cc \
//       managed_components/espressif__cjson/cJSON/cJSON.c -lm
//   /tmp/test_checklist_v2
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

// strlcpy: ESP-IDF on device, glibc on host

#include "business/checklist/checklist_model.h"
#include "business/checklist/checklist_parse.h"

static int failures = 0;
static int checks = 0;

static void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}

static void CheckEqStr(const char* got, const char* expected, const char* what) {
    ++checks;
    if (std::strcmp(got, expected) != 0) {
        ++failures;
        std::printf("FAIL: %s: got=%s expected=%s\n", what, got, expected);
    }
}

static const char* kV2Mixed = R"JSON({"code":0,"stale":false,"syncedAt":"2026-12-08T00:00:00+08:00","data":[
{"id":"ev0123456789abcdef","title":"Jamie小班課","planDate":"2026-12-08","planTime":"12:00","status":"pending","kind":"event","readonly":true,"meta":"12:00–13:00","endTime":"13:00","calendar":"dodo19852@msdo.tw"},
{"id":"evfedcba9876543210","title":"全天活動","planDate":"2026-12-08","planTime":"","status":"pending","kind":"event","readonly":true,"meta":"全天 · 圖書館","endTime":"","calendar":"個人"},
{"id":"gt1111111111111111","title":"逾期任務","planDate":"2026-12-06","planTime":"09:00","status":"pending","kind":"task","readonly":false,"meta":"","endTime":"","calendar":""},
{"id":"gt2222222222222222","title":"今日任務","planDate":"2026-12-08","planTime":"","status":"pending","kind":"task","readonly":false,"meta":"","endTime":"","calendar":""},
{"id":"gt3333333333333333","title":"已完成任務","planDate":"2026-12-08","planTime":"","status":"done","kind":"task","readonly":false,"meta":"","endTime":"","calendar":""}
]})JSON";

int main() {
    // --- v2 mixed parse ---
    ChecklistParseResult parsed = ChecklistParseItemsJson(kV2Mixed);
    Check(parsed.error == ChecklistParseError::None, "v2 parse ok");
    Check(parsed.items.size() == 5, "v2 parse count 5");
    Check(!parsed.stale, "v2 stale false");
    const auto& ev = parsed.items[0];
    Check(checklist_item_is_event(&ev), "event kind parsed");
    Check(checklist_item_readonly(&ev), "event readonly parsed");
    CheckEqStr(ev.meta, "12:00–13:00", "event meta parsed");
    CheckEqStr(ev.end_time, "13:00", "event endTime parsed");
    CheckEqStr(ev.calendar, "dodo19852@msdo.tw", "event calendar parsed");
    const auto& task = parsed.items[2];
    Check(!checklist_item_is_event(&task), "task kind parsed");
    Check(!checklist_item_readonly(&task), "task not readonly");

    // --- sort: events first (all-day before timed), tasks keep server order ---
    std::vector<checklist_cache_item_t> sorted = parsed.items;
    ChecklistSortForDisplay(sorted);
    CheckEqStr(sorted[0].id, "evfedcba9876543210", "sort all-day event first");
    CheckEqStr(sorted[1].id, "ev0123456789abcdef", "sort timed event second");
    CheckEqStr(sorted[2].id, "gt1111111111111111", "sort overdue task keeps server order");
    CheckEqStr(sorted[3].id, "gt2222222222222222", "sort today task keeps server order");
    CheckEqStr(sorted[4].id, "gt3333333333333333", "sort done task last (server order)");

    // --- counts exclude events ---
    Check(ChecklistPendingTaskCount(parsed.items) == 2, "pending task count excludes events+done");

    // --- tab membership ---
    Check(ChecklistItemInTab(ev, 0), "event in todo tab");
    Check(!ChecklistItemInTab(ev, 1), "event not in done tab");
    Check(ChecklistItemInTab(parsed.items[4], 1), "done task in done tab");
    Check(!ChecklistItemInTab(parsed.items[4], 0), "done task not in todo tab");

    // --- readonly guard (device-side complete/delete block) ---
    Check(ChecklistActionBlocked(ev), "event complete/delete blocked");
    Check(!ChecklistActionBlocked(task), "task complete/delete allowed");

    // --- stale flag ---
    ChecklistParseResult stale = ChecklistParseItemsJson(
        R"JSON({"code":0,"stale":true,"data":[{"id":"gt1","title":"舊資料","status":"pending","kind":"task"}]})JSON");
    Check(stale.error == ChecklistParseError::None && stale.stale, "stale true parsed");
    ChecklistParseResult v1 = ChecklistParseItemsJson(
        R"JSON({"code":0,"data":[{"id":"a1","title":"v1任務","planDate":"2026-12-08","planTime":"10:00","status":"pending"}]})JSON");
    Check(v1.error == ChecklistParseError::None && v1.items.size() == 1, "v1 response parses");
    Check(!checklist_item_is_event(&v1.items[0]) && !v1.stale, "v1 defaults task/not stale");

    // --- error paths ---
    Check(ChecklistParseItemsJson("not json").error == ChecklistParseError::ParseFail, "parse fail kind");
    ChecklistParseResult api_err = ChecklistParseItemsJson(R"JSON({"code":400,"msg":"readonly"})JSON");
    Check(api_err.error == ChecklistParseError::ApiError && api_err.server_msg == "readonly", "api error msg");
    Check(ChecklistParseItemsJson(R"JSON({"code":0,"data":{}})JSON").error == ChecklistParseError::DataFormat,
          "data format kind");

    // --- end_time payload passthrough ---
    const std::string with_end = ChecklistBuildCreatePayload("測試", "2026-12-09", "09:00", "10:30");
    Check(with_end.find("\"planEndTime\":\"10:30\"") != std::string::npos, "payload planEndTime present");
    Check(with_end.find("\"planTime\":\"09:00\"") != std::string::npos, "payload planTime present");
    const std::string no_end = ChecklistBuildCreatePayload("買牛奶", "", "", "");
    Check(no_end.find("planEndTime") == std::string::npos, "payload omits empty planEndTime");
    Check(no_end.find("planDate") == std::string::npos, "payload omits empty planDate");

    std::printf("%d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        std::printf("ALL PASS\n");
        return 0;
    }
    return 1;
}
