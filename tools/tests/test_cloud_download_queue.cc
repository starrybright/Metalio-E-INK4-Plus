// Host test: g++ -std=c++17 -I main tools/tests/test_cloud_download_queue.cc
//   main/business/cloud/cloud_download_queue.cc -o /tmp/test_cloud_download_queue
//   && /tmp/test_cloud_download_queue
#include <cstdio>
#include "business/cloud/cloud_download_queue.h"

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
    CloudDownloadQueue q;
    Check("empty has no pending work", !q.HasPendingWork());

    // 完整清單拉取後：Reset 全 Waiting，Stop 後全 Cancelled 可下載。
    q.Reset(3);
    Check("reset queues all", q.HasPendingWork());
    q.Stop();
    Check("stop drains pending", !q.HasPendingWork());
    Check("stop marks downloadable",
          q.Entry(0).state == CloudDownloadState::Cancelled &&
              q.Entry(1).state == CloudDownloadState::Cancelled);

    // 背景下載：當前項 + 等待項都算未排空，完成一項接續下一項。
    Check("enqueue first", q.Enqueue(1));
    Check("enqueue second", q.Enqueue(2));
    Check("duplicate enqueue rejected", !q.Enqueue(1));
    Check("start first", q.StartNext() == 1);
    Check("downloading state", q.Entry(1).state == CloudDownloadState::Downloading);
    Check("pending while downloading", q.HasPendingWork());
    Check("start next while busy keeps current", q.StartNext() == 1);
    q.Finish(true, true, "");
    Check("finished downloaded", q.Entry(1).state == CloudDownloadState::Downloaded);
    Check("waiting remains pending", q.HasPendingWork());
    Check("start second", q.StartNext() == 2);
    q.Finish(true, true, "");
    Check("drained after last finish", !q.HasPendingWork());

    // 下載中取消後可重新入列（離頁取消的舊路徑與頁內取消共用）。
    q.Reset(2);
    q.Stop();
    q.Enqueue(0);
    Check("restart current", q.StartNext() == 0);
    Check("cancel current", q.Cancel(0));
    Check("cancelling state", q.Entry(0).state == CloudDownloadState::Cancelling);
    Check("cancelling still pending", q.HasPendingWork());
    q.Finish(false, false, "");
    Check("cancelled after finish", q.Entry(0).state == CloudDownloadState::Cancelled);
    Check("drained after cancel finish", !q.HasPendingWork());
    Check("re-enqueue after cancel", q.Enqueue(0));
    Check("re-download starts", q.StartNext() == 0);
    q.Finish(false, false, "err");
    Check("failed state", q.Entry(0).state == CloudDownloadState::Failed);
    Check("re-enqueue after failure", q.Enqueue(0));

    // 等待項取消不影響當前項。
    q.Reset(3);
    q.Stop();
    q.Enqueue(0);
    q.Enqueue(1);
    q.Enqueue(2);
    q.StartNext();
    Check("cancel waiting", q.Cancel(1));
    Check("waiting cancelled", q.Entry(1).state == CloudDownloadState::Cancelled);
    Check("current untouched", q.Current() == 0 && q.HasPendingWork());
    q.Finish(true, true, "");
    Check("skips cancelled waiting", q.StartNext() == 2);
    q.Finish(true, true, "");
    Check("finally drained", !q.HasPendingWork());

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
