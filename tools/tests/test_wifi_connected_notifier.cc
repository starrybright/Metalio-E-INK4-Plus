// Host test: g++ -std=c++17 -pthread -I components/esp-wifi-connect/include
//   tools/tests/test_wifi_connected_notifier.cc -o /tmp/test_wifi_connected_notifier
//   && /tmp/test_wifi_connected_notifier
#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

#include "wifi_connected_notifier.h"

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
    // 配網接管先觸發，之後補來的 GOT_IP 不重複觸發。
    {
        WifiConnectedNotifier notifier;
        Check("adopt claims first", notifier.TryClaim());
        Check("got_ip after adopt suppressed", !notifier.TryClaim());
        Check("duplicate got_ip suppressed", !notifier.TryClaim());
    }
    // 交接期間 GOT_IP 搶先觸發，Adopt 驗證完成後不重複觸發。
    {
        WifiConnectedNotifier notifier;
        Check("got_ip during adopt claims first", notifier.TryClaim());
        Check("adopt after got_ip suppressed", !notifier.TryClaim());
    }
    // 斷線 Reset 後，下一次連上（常規 GOT_IP）照常觸發，且只觸發一次。
    {
        WifiConnectedNotifier notifier;
        Check("first connect claims", notifier.TryClaim());
        notifier.Reset();  // STA_DISCONNECTED / Stop / Pause / 關閉 Wi-Fi
        Check("reconnect claims again", notifier.TryClaim());
        Check("reconnect duplicate suppressed", !notifier.TryClaim());
    }
    // Adopt 失敗 Reset：交接期間已搶先通知也不卡住下一次連上。
    {
        WifiConnectedNotifier notifier;
        Check("got_ip before adopt failure claims", notifier.TryClaim());
        notifier.Reset();  // AdoptConnected 驗證失敗
        Check("next connect claims after adopt failure", notifier.TryClaim());
    }
    // Adopt 任務與事件任務併發搶 claim，每段連線恰好一個成功。
    {
        WifiConnectedNotifier notifier;
        bool exactly_one_each_round = true;
        for (int round = 0; round < 100; ++round) {
            std::atomic<int> claimed{0};
            std::vector<std::thread> threads;
            for (int i = 0; i < 16; ++i) {
                threads.emplace_back([&] {
                    if (notifier.TryClaim()) {
                        claimed.fetch_add(1);
                    }
                });
            }
            for (auto& thread : threads) {
                thread.join();
            }
            exactly_one_each_round = exactly_one_each_round && claimed.load() == 1;
            notifier.Reset();
        }
        Check("concurrent claim exactly one per round", exactly_one_each_round);
    }

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
