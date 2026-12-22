// Host test: g++ -std=c++17 -I main tools/tests/test_cloud_convert_merge.cc -o /tmp/test_cloud_convert_merge && /tmp/test_cloud_convert_merge
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include "business/cloud/cloud_convert_merge.h"

static int g_pass = 0, g_fail = 0;
static void Check(const char* name, bool cond) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL %s\n", name);
    }
}

// CloudPushResource 形狀替身（合併邏輯以 template 解耦）。
struct Item {
    std::string task_id;
    std::string name;
    std::string download_url;
    uint64_t file_size = 0;
    std::string sha256;
    std::string format;
    std::string status;
    uint64_t page_count = 0;
    uint64_t progress_done = 0;
    uint64_t progress_total = 0;
    std::string status_reason;
};

int main() {
    using namespace cloud_convert;

    Check("status parse", ParseStatus("converting") == Status::kConverting &&
                              ParseStatus("FAILED") == Status::kFailed &&
                              ParseStatus("") == Status::kReady &&
                              ParseStatus("ready") == Status::kReady &&
                              ParseStatus("queued") == Status::kOther);
    Check("percent", Percent(0, 0) == -1 && Percent(42, 100) == 42 &&
                         Percent(1, 3) == 33 && Percent(150, 100) == 100 &&
                         Percent(0, 200) == 0);
    Check("fail reason classify",
          ClassifyFailReason("timeout") == FailReason::kTimeout &&
          ClassifyFailReason("convert_timed_out") == FailReason::kTimeout &&
          ClassifyFailReason("unsupported_format") == FailReason::kUnsupported &&
          ClassifyFailReason("source_not_found") == FailReason::kSourceUnavailable &&
          ClassifyFailReason("file_too_large") == FailReason::kTooLarge &&
          ClassifyFailReason("something_else") == FailReason::kUnknown &&
          ClassifyFailReason("") == FailReason::kUnknown);

    std::vector<Item> current = {
        {"a", "A.cbz", "", 0, "", "CBZ", "converting", 0, 10, 100, ""},
        {"b", "B.cbz", "", 0, "", "CBZ", "converting", 0, 0, 0, ""},
        {"c", "C.cbz", "http://x/c", 500, "sha-c", "CBZ", "ready", 50, 0, 0, ""},
        {"d", "D.cbz", "", 0, "", "CBZ", "converting", 0, 5, 10, ""},
    };
    std::vector<Item> fresh = {
        {"a", "A-renamed.cbz", "", 0, "", "CBZ", "converting", 0, 42, 100, ""},
        {"b", "B.cbz", "http://x/b", 900, "sha-b", "CBZ", "ready", 80, 80, 80, ""},
        {"c", "C.cbz", "http://x/c", 500, "sha-c", "CBZ", "ready", 50, 0, 0, ""},
        {"d", "D.cbz", "", 0, "", "CBZ", "failed", 0, 5, 10, "timeout"},
        {"e", "E.cbz", "", 0, "", "CBZ", "converting", 0, 1, 10, ""},
    };
    auto changes = Merge(current, fresh);
    Check("merge change count", changes.size() == 3);
    Check("merge progress only", current[0].progress_done == 42 &&
                                     Percent(current[0].progress_done,
                                             current[0].progress_total) == 42 &&
                                     current[0].name == "A.cbz");  // 名稱不更新
    Check("merge converting->ready fields",
          current[1].status == "ready" && current[1].file_size == 900 &&
              current[1].sha256 == "sha-b" && current[1].download_url == "http://x/b" &&
              current[1].page_count == 80);
    Check("merge unchanged row untouched", current[2].status == "ready" &&
                                               current[2].file_size == 500);
    Check("merge converting->failed reason",
          current[3].status == "failed" && current[3].status_reason == "timeout");
    bool saw_ready_transition = false, saw_failed_transition = false, saw_progress = false;
    for (const auto& change : changes) {
        saw_ready_transition = saw_ready_transition ||
                               (change.index == 1 && change.status_changed &&
                                change.from == Status::kConverting &&
                                change.to == Status::kReady);
        saw_failed_transition = saw_failed_transition ||
                                (change.index == 3 && change.status_changed &&
                                 change.to == Status::kFailed);
        saw_progress = saw_progress ||
                       (change.index == 0 && !change.status_changed);
    }
    Check("merge transitions flagged",
          saw_ready_transition && saw_failed_transition && saw_progress);
    Check("merge keeps list size (new row ignored, missing row kept)",
          current.size() == 4);

    // 無變化合併回空；fresh 缺列不刪 current。
    Check("merge no-op", Merge(current, current).empty());
    std::vector<Item> partial = {current[0]};
    Check("merge partial fresh keeps rows", Merge(current, partial).empty() &&
                                                current.size() == 4);
    Check("has converting", HasConverting(current));
    std::vector<Item> done = {{"x", "X", "u", 1, "s", "CBZ", "ready", 1, 0, 0, ""}};
    Check("no converting when ready", !HasConverting(done));

    // 輪詢決策：5 秒、converting、可見頁；下載/對話框/在途暫停。
    PollContext ctx;
    ctx.has_converting = true;
    ctx.mode_app = true;
    ctx.elapsed_ms = 5000;
    Check("poll due", ShouldPoll(ctx));
    ctx.elapsed_ms = 4999;
    Check("poll throttled", !ShouldPoll(ctx));
    ctx.elapsed_ms = 60000;
    ctx.downloading = true;
    Check("poll paused downloading", !ShouldPoll(ctx));
    ctx.downloading = false;
    ctx.dialog_open = true;
    Check("poll paused dialog", !ShouldPoll(ctx));
    ctx.dialog_open = false;
    ctx.request_inflight = true;
    Check("poll paused inflight", !ShouldPoll(ctx));
    ctx.request_inflight = false;
    ctx.has_converting = false;
    Check("poll stops without converting", !ShouldPoll(ctx));
    ctx.has_converting = true;
    ctx.mode_app = false;
    Check("poll only app mode", !ShouldPoll(ctx));

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
