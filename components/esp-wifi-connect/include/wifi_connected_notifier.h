#ifndef WIFI_CONNECTED_NOTIFIER_H_
#define WIFI_CONNECTED_NOTIFIER_H_

#include <atomic>

/**
 * 連上通知的單次觸發守衛（純邏輯，可主機測試）。
 *
 * 同一次連線可能由兩條路徑發布 connected：常規 GOT_IP 事件，以及配網成功後
 * WifiStation::AdoptConnected 接管已取得 IP 的連線。兩者共用此守衛，
 * TryClaim() 只有第一個呼叫者回傳 true，確保 on_connected 只觸發一次，
 * 不論 Adopt 後又收到 GOT_IP、或 GOT_IP 搶在 Adopt 驗證完成前先到。
 *
 * 連線結束（斷線、Stop、PauseForLp、使用者關閉 Wi-Fi、Adopt 失敗）時
 * 呼叫端須 Reset()，下一次連上才能再次觸發。
 */
class WifiConnectedNotifier {
public:
    /** @brief 嘗試取得本次連線的通知權；已有人觸發過則回傳 false。 */
    bool TryClaim() { return !claimed_.exchange(true); }
    /** @brief 連線結束時重置，允許下一次連上再次通知。 */
    void Reset() { claimed_.store(false); }

private:
    std::atomic<bool> claimed_{false};
};

#endif  // WIFI_CONNECTED_NOTIFIER_H_
