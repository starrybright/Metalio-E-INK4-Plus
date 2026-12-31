#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <strings.h>
#include <utility>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "bluetooth_control.h"
#include "bluetooth_devices_store.h"
#include "assets/lang_bluetooth.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/audio/bluetooth/simple_uart.hpp"
#include "boards/common/power/power_hw.h"
#include "boards/common/storage/sd_access.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* TAG = "BluetoothControl";
static constexpr int64_t kUpgradeStallUs = 60 * 1000000LL; // 进度长时间不变时解除输入锁定
static constexpr int64_t kUpgradeDoneUs = 3 * 1000000LL; // 100% 显示时长
enum class BtActivity { Idle, Command, Standby };

static std::atomic<BtMode> s_mode{BtMode::kMode1};
// 已下发但尚未收到 SET MODE 确认的模式；离页后迟到确认仍须接收并更新状态，
// 不能只靠命令结束后的 3 秒接收窗口。确认与请求一致时清除，新命令覆盖旧请求。
static std::atomic<BtMode> s_pending_mode{BtMode::kNone};
static int64_t s_connect_deadline_us = 0;
static uint32_t s_connect_generation = 0;   // 连接尝试代次，期限定时器据此辨认是否过期
static int64_t s_late_connect_until_us = 0; // 期限到期后仍接受迟到 CONNECT SUCCESS 的宽限截止
static esp_timer_handle_t s_connect_timer = nullptr;
static std::atomic<uint32_t> s_connect_timer_generation{0};
// 上游活动状态机取代我方 s_busy：Idle 可下命令、Command 执行中、
// Standby 待机暂停（命令一律拒收，Resume 後回 Idle 喚回）。
static std::atomic<BtActivity> s_activity{BtActivity::Idle};
static std::atomic<bool> s_view_active{false};
static bool s_sco_up = false;
static uint32_t s_voice_clients = 0;  // 希望使用耳机麦克风的客户端位掩码（期望状态，非实际 SCO）
// SCO 期望/实际对账：请求只改期望并投递后台对账，不阻塞语音任务。
// 每次请求递增代次；某代次尝试失败后不再自动重试，等下一次请求再试，
// 且失败不清除任何客户端的持有位（包含 WorkBuddy）。
static uint32_t s_voice_generation = 1;  // 从 1 起，避免与 failed 初值 0 相撞吞掉首次对账
static int64_t s_sco_setup_us = 0;       // 最近一次 SETUP SCO 时间，辨认建立后立即掉线
static uint32_t s_voice_failed_generation = 0;
static bool s_voice_worker_active = false;  // 对账任务已投递或执行中（合并重复投递）
static std::condition_variable s_reply;
static uint32_t s_fact_revision = 0;
static std::atomic<int64_t> s_receive_until_us{0};
static std::mutex s_mutex;
static BluetoothControlSnapshot s_snapshot{1};
static std::string s_rx_buffer;
static bool s_rx_overflow_reported = false;
static BtDevice s_target;
static bool audio_power_held = false;
static int64_t s_upgrade_until_us = 0;
static bool s_upgrade = false; // 模式 3 用于手机升级，沿用该模式的音频电源需求
static bool s_leave_pending = false; // 命令执行期间离页，由当前任务收尾

static void SetStatusLocked(const char* text) {
    std::snprintf(s_snapshot.status, sizeof(s_snapshot.status), "%s", text ? text : "");
    ++s_snapshot.status_revision;
    ++s_snapshot.revision;
}

static void SetStatus(const char* text) {
    std::lock_guard<std::mutex> lock(s_mutex);
    SetStatusLocked(text);
}

static void SetAudioPowerLocked(bool enabled) {
    if (audio_power_held == enabled || (enabled && s_activity == BtActivity::Standby)) {
        return;
    }
    if (enabled) {
        PowerPolicy::GetInstance().Acquire(PowerNeed::BtAudio);
    } else {
        PowerPolicy::GetInstance().Release(PowerNeed::BtAudio);
    }
    audio_power_held = enabled;
}

static bool UpgradeInProgressLocked() {
    return s_upgrade_until_us && s_snapshot.upgrade_percent < 100;
}

static void ClearUpgradeProgressLocked() {
    s_upgrade_until_us = 0;
    s_snapshot.upgrade_percent = -1;
}

static void SetUpgradeLocked(bool enabled) {
    if (s_upgrade != enabled) {
        s_upgrade = enabled;
        ClearUpgradeProgressLocked();
        ++s_snapshot.revision;
    }
}

static void ResetLinkLocked() {
    s_snapshot.connection = ConnState::kIdle;
    s_connect_deadline_us = 0;
    s_late_connect_until_us = 0;
    s_sco_up = false;
    s_sco_setup_us = 0;
    s_voice_clients = 0;
    s_voice_failed_generation = 0;
    SetAudioPowerLocked(s_mode == BtMode::kMode3);
    s_reply.notify_all();
}

// 连接 30 秒期限到期：状态回到空闲，但保留目标与 30 秒宽限，芯片迟到的
// CONNECT SUCCESS 仍可把状态与已保存清单补正，而不是被当成无关事件丢弃。
static void ExpireConnectLocked(int64_t now_us) {
    ESP_LOGW(TAG, "operation=connect result=no_reply");
    ResetLinkLocked();
    s_late_connect_until_us = now_us + 30000000;
    SetStatusLocked(LangString_BT_CONNECT_TIMEOUT);
}

static void ReconcileVoicePath();

// 调用方须持有 s_mutex；期望与实际不一致时投递唯一的后台对账任务。
static void ScheduleVoiceReconcileLocked() {
    if (s_voice_worker_active) {
        return;
    }
    s_voice_worker_active = true;
    // Cleanup 领域不阻塞语音/音频/联网任务；对账路径不碰 NVS、SD 与 codec，
    // 可跑在其 PSRAM 栈上。投递失败时下一次请求或 SCO 事件会再触发。
    if (!TaskExecutor::Schedule([] { ReconcileVoicePath(); }, TaskDomain::Cleanup)) {
        s_voice_worker_active = false;
        ESP_LOGW(TAG, "operation=voice_path stage=submit result=rejected");
    }
}

// 上游待機暫停：共享 GPIO 串口時，升級中／語音持有／功放需求（模式 3 除外）
// 或命令執行中一律拒絕待機；暫停只切活動狀態與功放需求，不動模式與鏈路，
// Resume 回 Idle 後命令與 SCO 對帳即可喚回。
bool BluetoothPauseForStandby() {
    if (!BluetoothAudio_SharesGpioUart()) {
        return true;
    }
    std::lock_guard<std::mutex> lock(s_mutex);
    BtActivity idle = BtActivity::Idle;
    if (s_upgrade || s_voice_clients || (audio_power_held && s_mode != BtMode::kMode3) ||
        !s_activity.compare_exchange_strong(idle, BtActivity::Standby)) {
        return false;
    }
    SetAudioPowerLocked(false);
    return true;
}

void BluetoothResumeAfterStandby() {
    std::lock_guard<std::mutex> lock(s_mutex);
    BtActivity paused = BtActivity::Standby;
    if (s_activity.compare_exchange_strong(paused, BtActivity::Idle)) {
        SetAudioPowerLocked(s_mode == BtMode::kMode3);
        // 待機期間擱置的 SCO 期望/實際不一致，喚回後補對帳。
        if ((s_voice_clients != 0) != s_sco_up) {
            ScheduleVoiceReconcileLocked();
        }
    }
}

static void QueueDevicesLocked(BtDeviceAction action, BtDevice device, unsigned generation) try {
    if (!TaskExecutor::Schedule([action, device, generation] {
        std::vector<BtDevice> devices;
        bool ok = false;
        try {
            ok = BluetoothUpdateDevices(action, device, generation, devices);
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=devices result=no_memory");
        }
        std::lock_guard<std::mutex> lock(s_mutex);
        if (generation != SdAccessMountGeneration()) {
            return;
        }
        if (!ok) {
            SetStatusLocked(LangString_BT_DEVICES_SAVE_FAILED);
            return;
        }
        if (action == BtDeviceAction::Remove && s_snapshot.connection == ConnState::kIdle &&
            strcasecmp(s_target.address, device.address) == 0) {
            s_target = {};
        }
        s_snapshot.saved = std::move(devices);
        ++s_snapshot.saved_revision;
        ++s_snapshot.revision;
    }, TaskDomain::Storage)) {
        ESP_LOGE(TAG, "operation=devices stage=submit result=rejected");
        SetStatusLocked(LangString_COMMON_MEMORY_RETRY);
    }
} catch (const std::bad_alloc&) {
    ESP_LOGE(TAG, "operation=devices stage=submit result=no_memory");
    SetStatusLocked(LangString_COMMON_MEMORY_RETRY);
}

void BluetoothLoadDevices() {
    std::lock_guard<std::mutex> lock(s_mutex);
    s_snapshot.saved.clear();
    ++s_snapshot.saved_revision;
    ++s_snapshot.revision;
    QueueDevicesLocked(BtDeviceAction::Load, {}, SdAccessMountGeneration());
}

static void Bluetooth_trim_line(std::string& line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) {
        line.pop_back();
    }
    size_t start = 0;
    while (start < line.size() && line[start] == ' ') {
        ++start;
    }
    if (start > 0) {
        line = line.substr(start);
    }
}

static bool ParseDevice(const std::string& line, BtDevice& device) {
    if (line.rfind("AT+BT:", 0) != 0) {
        return false;
    }
    const char* address = line.c_str() + 6;
    if (std::strspn(address, "0123456789abcdefABCDEF") < kAddrHexLen) {
        return false;
    }
    std::memcpy(device.address, address, kAddrHexLen);
    const char* name = address + kAddrHexLen;
    std::memcpy(device.name, name, SdUtf8PrefixLength(name, sizeof(device.name) - 1));
    return true;
}

static bool Send(const char* command, const char* stage) {
    if (!SimpleUart::getInstance().isInitialized()) {
        ESP_LOGW(TAG, "operation=command stage=%s result=uart_unavailable", stage);
        SetStatus(LangString_BT_UART_NOT_INIT);
        return false;
    }
    if (SimpleUart::getInstance().sendString(command)) {
        return true;
    }
    ESP_LOGW(TAG, "operation=command stage=%s result=send_failed", stage);
    SetStatus(LangString_BT_COMMAND_FAILED);
    return false;
}

static const char* ModeStatus(BtMode mode, bool confirmed) {
    switch (mode) {
        case BtMode::kMode1: return confirmed ? LangString_BT_MODE1_SET : LangString_BT_SWITCH_MODE1;
        case BtMode::kMode2: return confirmed ? LangString_BT_MODE2_SET : LangString_BT_SWITCH_MODE2;
        case BtMode::kMode3: return confirmed ? LangString_BT_MODE3_SET : LangString_BT_SWITCH_MODE3;
        case BtMode::kMode5: return confirmed ? LangString_BT_MODE5_SET : LangString_BT_SWITCH_MODE5;
        default: return nullptr;
    }
}

static void ApplyMode(BtMode mode, bool leaving = false) {
    const bool upgrade = mode == BtMode::kUpgrade;
    const auto target = upgrade ? BtMode::kMode3 : mode;
    bool wait_ack;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (!leaving && UpgradeInProgressLocked()) {
            SetStatusLocked(LangString_BT_BUSY);
            return;
        }
        wait_ack = upgrade || s_upgrade;
        if (target == BtMode::kMode3) {
            // 升级和接收共用模式 3，已确认时只切换用途。
            SetUpgradeLocked(upgrade);
            if (wait_ack && s_mode == target) {
                return;
            }
            SetAudioPowerLocked(true);
        }
        if (!upgrade) {
            SetStatusLocked(ModeStatus(mode, false));
        }
    }
    // 确认可能在离页且命令接收窗口结束后才到，先保留待确认状态持续接收；
    // wait_ack 路径确认可能在 SendMode 內即到達，ConfirmModeLocked 會清除。
    s_pending_mode.store(target);
    const auto err = BluetoothAudio_SendMode(static_cast<unsigned>(target), wait_ack);
    if (err == ESP_OK) {
        return;
    }
    // 逾時代表命令已下發、確認可能遲到，保留待確認；硬失敗才清除。
    if (err != ESP_ERR_TIMEOUT && s_pending_mode.load() == target) {
        s_pending_mode.store(BtMode::kNone);
    }
    ESP_LOGW(TAG, "operation=set_mode mode=%u code=%d", unsigned(target), int(err));
    std::lock_guard<std::mutex> lock(s_mutex);
    SetStatusLocked(err == ESP_ERR_INVALID_STATE ? LangString_BT_UART_NOT_INIT : LangString_BT_COMMAND_FAILED);
    if (upgrade || leaving) {
        SetUpgradeLocked(false);
    }
    SetAudioPowerLocked(s_mode == BtMode::kMode3 || s_voice_clients != 0);
}

template <typename Command>
static bool SubmitCommand(Command command, TaskDomain domain = TaskDomain::Network) try {
    BtActivity idle = BtActivity::Idle;
    if (!s_activity.compare_exchange_strong(idle, BtActivity::Command)) {
        if (idle == BtActivity::Command) {
            SetStatus(LangString_BT_BUSY);
        }
        return false;
    }
    if (TaskExecutor::Schedule([command = std::move(command)] {
        PowerNeedHold hold(PowerNeed::StandbyInhibit);
        struct BusyGuard {
            ~BusyGuard() {
                std::unique_lock<std::mutex> lock(s_mutex);
                if (s_leave_pending && s_upgrade) {
                    lock.unlock();
                    ApplyMode(BtMode::kMode1, true);
                    lock.lock();
                }
                s_leave_pending = false;
                s_receive_until_us.store(esp_timer_get_time() + 3000000);
                s_activity.store(BtActivity::Idle, std::memory_order_release);
                ++s_snapshot.revision;
            }
        } guard;
        try {
            command();
        } catch (const std::bad_alloc&) {
            SetStatus(LangString_COMMON_MEMORY_RETRY);
            ESP_LOGE(TAG, "operation=command stage=execute result=no_memory");
        }
    }, domain)) {
        return true;
    }
    s_activity.store(BtActivity::Idle, std::memory_order_release);
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGW(TAG, "operation=command stage=submit result=rejected");
    return false;
} catch (const std::bad_alloc&) {
    s_activity.store(BtActivity::Idle, std::memory_order_release);
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGE(TAG, "operation=command stage=submit result=no_memory");
    return false;
}

void BluetoothLeaveControlPage() {
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_view_active = false;
        // 离页时先结清已到期的连接期限，不等下次进页轮询才发现。
        if (s_snapshot.connection == ConnState::kConnecting && esp_timer_get_time() >= s_connect_deadline_us) {
            ExpireConnectLocked(esp_timer_get_time());
        }
        s_leave_pending = s_activity == BtActivity::Command;
        if (s_leave_pending || !s_upgrade) {
            return;
        }
    }
    auto restore = [] { ApplyMode(BtMode::kMode1, true); };
    if (!SubmitCommand(restore) && !SubmitCommand(restore, TaskDomain::NetworkIo)) {
        std::lock_guard<std::mutex> lock(s_mutex);
        SetUpgradeLocked(false);
    }
}

bool Bluetooth_send_hid_shortcut(const char* shortcut) try {
    if (!shortcut || std::strlen(shortcut) > 32 || std::strpbrk(shortcut, "\r\n")) {
        return false;
    }
    const bool releasing = strcmp(shortcut, "ALT,UP") == 0 || strcmp(shortcut, "RELEASE") == 0;
    // 释放指令不得被模式切换或复位的忙标记拦截。
    if (!releasing) {
        if (s_activity != BtActivity::Idle) {
            return false;
        }
        if (s_mode != BtMode::kMode5) {
            SetStatus(LangString_BT_HID_NEED_MODE5);
            return false;
        }
    }
    auto& uart = SimpleUart::getInstance();
    if (!uart.isInitialized()) {
        SetStatus(LangString_BT_UART_NOT_INIT);
        return false;
    }
    // 仅由固定按钮传入键名及按下、释放动作。
    const std::string command = std::string("AT+SHORTCUT=") + shortcut + "\r";
    SetStatus(LangString_BT_HID_WAITING);
    if (!uart.sendString(command)) {
        SetStatus(LangString_BT_HID_SEND_FAILED);
        ESP_LOGW(TAG, "HID shortcut TX failed");
        return false;
    }
    return true;
} catch (const std::bad_alloc&) {
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGE(TAG, "operation=shortcut stage=allocate result=no_memory");
    return false;
}

bool Bluetooth_query_name() {
    return Send("AT+GLBN=1\r\n", "query_name");
}

static void ConfirmModeLocked(BtMode mode, const char* status) {
    // 只清除与本次确认一致的待确认请求：迟到的旧模式确认不能吞掉
    // 更新命令的待确认状态，其确认到达时仍须被接收。
    if (s_pending_mode.load() == mode) {
        s_pending_mode.store(BtMode::kNone);
    }
    if (mode != BtMode::kMode3) {
        SetUpgradeLocked(false);
    }
    if (s_mode.exchange(mode) != mode || mode != BtMode::kMode2) {
        s_snapshot.scanning = false;
        ResetLinkLocked();
    }
    SetStatusLocked(s_upgrade ? nullptr : status);
}

static void HandleLineLocked(const std::string& raw_line) {
    std::string line = raw_line;
    Bluetooth_trim_line(line);
    if (line.empty()) {
        return;
    }

    if (line == "AT+SHORTCUT=OK") {
        SetStatusLocked(LangString_BT_HID_SUBMITTED);
        return;
    }
    if (line == "AT+SHORTCUT=ERR") {
        SetStatusLocked(LangString_BT_HID_INVALID);
        return;
    }
    if (line == "AT+SHORTCUT=DISCONNECTED") {
        SetStatusLocked(LangString_BT_HID_DISCONNECTED);
        return;
    }

    constexpr const char* kNamePrefix = "AT+LOCAL_NAME=";
    if (line.rfind(kNamePrefix, 0) == 0) {
        const std::string name = line.substr(strlen(kNamePrefix));
        // 改名响应可能回显整个设置命令；重启后的查询结果才是名称。
        if (!name.empty() && name.size() <= 63 && name.rfind("AT+SLBN=", 0) != 0 &&
            name.find_first_of("\r\n") == std::string::npos) {
            std::snprintf(s_snapshot.name, sizeof(s_snapshot.name), "%s", name.c_str());
            ++s_snapshot.revision;
        }
        return;
    }

    constexpr char kUpdatePrefix[] = "AT+UPDATE=";
    constexpr size_t prefix_len = sizeof(kUpdatePrefix) - 1;
    if (s_upgrade && s_mode == BtMode::kMode3 && line.size() <= prefix_len + 3 &&
        line.rfind(kUpdatePrefix, 0) == 0) {
        unsigned percent;
        const char* end = line.data() + line.size();
        const auto [next, error] = std::from_chars(line.data() + prefix_len, end, percent);
        if (error == std::errc{} && next == end && percent <= 100 && s_snapshot.upgrade_percent != int(percent)) {
            s_snapshot.upgrade_percent = int(percent);
            s_upgrade_until_us = esp_timer_get_time() + (percent == 100 ? kUpgradeDoneUs : kUpgradeStallUs);
            ++s_snapshot.revision;
        }
        return;
    }

    BtDevice dev{};
    if (s_mode == BtMode::kMode2 && ParseDevice(line, dev)) {
        auto& devices = s_snapshot.devices;
        const auto found = std::find_if(devices.begin(), devices.end(), [&](const auto& item) {
            return strcasecmp(item.address, dev.address) == 0;
        });
        if (found != devices.end()) {
            if (std::strcmp(found->name, dev.name) == 0) {
                return;
            }
            *found = dev;
        } else if (devices.size() < 64) {
            devices.push_back(dev);
        } else {
            return;
        }
        ++s_snapshot.devices_revision;
        ++s_snapshot.revision;
        return;
    }
    if (line.rfind("AT+", 0) == 0) {
        return;
    }
    const auto mode = static_cast<BtMode>(BluetoothAudio_ParseMode(line.c_str()));
    if (const char* status = ModeStatus(mode, true)) {
        ConfirmModeLocked(mode, status);
        return;
    }
    const bool disconnected = line == "REMOTE DISCON" || line == "DISCONNECTED" || line == "DISCONNECT";
    if (s_upgrade && (disconnected || line == "ERROR" || line == "FAIL")) {
        if (UpgradeInProgressLocked()) {
            ESP_LOGW(TAG, "operation=phone_upgrade result=interrupted percent=%d", s_snapshot.upgrade_percent);
            SetStatusLocked(LangString_UPGRADE_FAILED);
        }
        // 超时去重只在本次连接内有效，完成后的断开保留 100% 提示。
        if (s_snapshot.upgrade_percent != 100) {
            ClearUpgradeProgressLocked();
        }
        return;
    }
    if (s_mode != BtMode::kMode2) {
        return;
    }
    if (line == "INQUIRING START") {
        s_snapshot.scanning = true;
        SetStatusLocked(LangString_BT_SCANNING);
        return;
    }
    if (line == "INQ COMPLETE") {
        s_snapshot.scanning = false;
        ++s_snapshot.devices_revision;
        char status[64];
        snprintf(status, sizeof(status), LangString_BT_SCAN_DONE_FMT, static_cast<int>(s_snapshot.devices.size()));
        SetStatusLocked(status);
        return;
    }

    if (line == "FACT SUCCESS") {
        ++s_fact_revision;
        s_target = {};
        ResetLinkLocked();
        SetStatusLocked(LangString_SETTINGS_NOT_CONNECTED);
    } else if (disconnected) {
        ResetLinkLocked();
        SetStatusLocked(LangString_SETTINGS_NOT_CONNECTED);
    } else if (line == "CONNECT SUCCESS" &&
               (s_snapshot.connection == ConnState::kConnecting ||
                (s_snapshot.connection == ConnState::kIdle && s_target.address[0] != '\0' &&
                 esp_timer_get_time() <= s_late_connect_until_us))) {
        // 含期限到期后的迟到成功：芯片实际已连接，状态与已保存清单一并补正。
        s_snapshot.connection = ConnState::kConnected;
        s_connect_deadline_us = 0;
        s_late_connect_until_us = 0;
        SetStatusLocked(LangString_BT_CONNECT_OK);
        QueueDevicesLocked(BtDeviceAction::Remember, s_target, SdAccessMountGeneration());
    } else if (line == "CONNECT TIMEOUT" && s_snapshot.connection == ConnState::kConnecting) {
        ResetLinkLocked();
        SetStatusLocked(LangString_BT_CONNECT_TIMEOUT);
    } else if (line == "CONNECT TIMEOUT" && s_snapshot.connection == ConnState::kIdle &&
               esp_timer_get_time() <= s_late_connect_until_us) {
        // 芯片明确回报失败，结束迟到成功宽限，之后的 SUCCESS 不再认领。
        s_late_connect_until_us = 0;
        SetStatusLocked(LangString_BT_CONNECT_TIMEOUT);
    } else if (s_snapshot.connection == ConnState::kConnected && (line == "SETUP SCO" || line == "DISC SCO")) {
        s_sco_up = line == "SETUP SCO";
        if (s_sco_up) {
            s_sco_setup_us = esp_timer_get_time();
        } else if (s_voice_clients != 0 && s_sco_setup_us != 0 &&
                   esp_timer_get_time() - s_sco_setup_us < 2000000) {
            // SCO 建立后 2 秒内就掉线视为本代次失败，不自动循环重试
            // （耳机反复拒绝 SCO 时避免 PP/BTSCO 来回下发）；稳定运行
            // 后掉线则仍由下方对账恢复一次，下一次请求也可再试。
            s_voice_failed_generation = s_voice_generation;
        }
        if (!s_sco_up && !s_voice_clients) {
            SetAudioPowerLocked(s_mode == BtMode::kMode3);
        }
        // 期望与实际不一致时后台对账：迟到 SETUP 而无人要用麦时关 SCO；
        // SCO 自行掉线而客户端仍持有时尝试恢复。不清除客户端持有位，
        // 释放与否由各客户端自己的请求决定。
        if ((s_voice_clients != 0) != s_sco_up) {
            ScheduleVoiceReconcileLocked();
        }
        SetStatusLocked(s_sco_up ? LangString_BT_CALL_MODE_SCO : LangString_BT_MUSIC_MODE_SCO);
        s_reply.notify_all();
    }
}

static void OnUartData(const std::vector<uint8_t>& data) {
    if (data.empty() || (!s_view_active && s_activity == BtActivity::Idle && s_mode != BtMode::kMode2 &&
                         s_mode != BtMode::kMode3 && s_pending_mode.load() == BtMode::kNone &&
                         esp_timer_get_time() >= s_receive_until_us.load() &&
                         BluetoothAudio_GetState() != BluetoothAudioState::Initializing)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_rx_buffer.size() + data.size() > 2048) {
            s_rx_buffer.clear();
            if (!s_rx_overflow_reported) {
                s_rx_overflow_reported = true;
                ESP_LOGW(TAG, "operation=receive result=discard_overflow");
            }
            return;
        }
        s_rx_buffer.append(data.begin(), data.end());
        size_t consumed = 0;
        for (;;) {
            const auto end = s_rx_buffer.find('\n', consumed);
            if (end == std::string::npos) {
                break;
            }
            HandleLineLocked(s_rx_buffer.substr(consumed, end - consumed));
            consumed = end + 1;
        }
        s_rx_buffer.erase(0, consumed);
    }
}

void BluetoothStartControl() {
    const bool active = s_view_active.exchange(true);
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_snapshot.connection == ConnState::kConnecting && esp_timer_get_time() >= s_connect_deadline_us) {
            ExpireConnectLocked(esp_timer_get_time());
        }
        s_rx_overflow_reported = false;
        if (!active && s_activity == BtActivity::Idle && s_mode != BtMode::kMode2) {
            s_rx_buffer.clear();
        }
    }
    SimpleUart::getInstance().registerCallback(OnUartData);
}

bool BluetoothReadControl(BluetoothControlSnapshot& snapshot) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_snapshot.connection == ConnState::kConnecting && esp_timer_get_time() >= s_connect_deadline_us) {
        ExpireConnectLocked(esp_timer_get_time());
    }
    if (s_upgrade_until_us && esp_timer_get_time() >= s_upgrade_until_us) {
        if (UpgradeInProgressLocked()) {
            ESP_LOGW(TAG, "operation=phone_upgrade result=stalled percent=%d", s_snapshot.upgrade_percent);
            SetStatusLocked(LangString_BT_UPGRADE_TIMEOUT);
        } else {
            ++s_snapshot.revision;
        }
        // 保留最后一次上报，重复帧不能让超时或已完成的弹窗重新锁屏。
        s_upgrade_until_us = 0;
    }
    if (snapshot.revision == s_snapshot.revision) {
        return false;
    }
    if (snapshot.devices_revision != s_snapshot.devices_revision) {
        snapshot.devices = s_snapshot.devices;
    }
    if (snapshot.saved_revision != s_snapshot.saved_revision) {
        snapshot.saved = s_snapshot.saved;
        snapshot.saved_revision = s_snapshot.saved_revision;
    }
    snapshot.devices_revision = s_snapshot.devices_revision;
    snapshot.status_revision = s_snapshot.status_revision;
    std::memcpy(snapshot.status, s_snapshot.status, sizeof(snapshot.status));
    std::memcpy(snapshot.name, s_snapshot.name, sizeof(snapshot.name));
    std::memcpy(snapshot.last_address, s_target.address, sizeof(snapshot.last_address));
    snapshot.connection = s_snapshot.connection;
    snapshot.scanning = s_snapshot.scanning;
    snapshot.upgrade_percent = s_upgrade_until_us ? s_snapshot.upgrade_percent : -1;
    snapshot.revision = s_snapshot.revision;
    return true;
}

BtMode BluetoothCurrentMode() {
    std::lock_guard<std::mutex> lock(s_mutex);
    const auto mode = s_mode.load();
    return mode == BtMode::kMode3 && s_upgrade ? BtMode::kUpgrade : mode;
}

bool BluetoothCommandsBusy() { return s_activity == BtActivity::Command; }

bool Bluetooth_send_mode_command(BtMode mode) {
    if (mode != BtMode::kUpgrade && !ModeStatus(mode, false)) {
        return false;
    }
    return SubmitCommand([mode] { ApplyMode(mode); });
}

bool BluetoothScanDevices() {
    if (BluetoothCurrentMode() != BtMode::kMode2) {
        SetStatus(LangString_BT_NEED_MODE2);
        return false;
    }
    return SubmitCommand([] {
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_snapshot.scanning = true;
            s_snapshot.devices.clear();
            ++s_snapshot.devices_revision;
        }
        SetStatus(LangString_BT_SCAN_START);
        if (!Send("AT+INQUIRING\r\n", "scan")) {
            std::lock_guard<std::mutex> lock(s_mutex);
            s_snapshot.scanning = false;
            ++s_snapshot.devices_revision;
            ++s_snapshot.revision;
        }
    });
}

static bool EndLink(bool forget) {
    if (!BluetoothAudio_SupportsLinkCommands()) {
        SetStatus(LangString_BT_LINK_VERSION);
        return false;
    }
    std::unique_lock<std::mutex> lock(s_mutex);
    const auto revision = s_fact_revision;
    for (int attempt = 0; attempt < (forget ? 1 : 2); ++attempt) {
        lock.unlock();
        if (!Send(forget ? "AT+FACT=1\r\n" : "AT+DISCONNECT=1\r\n", forget ? "forget" : "disconnect")) {
            return false;
        }
        lock.lock();
        if (s_reply.wait_for(lock, std::chrono::seconds(2), [&] {
                return s_mode != BtMode::kMode2 ||
                       (forget ? s_fact_revision != revision : s_snapshot.connection == ConnState::kIdle);
            })) {
            return s_mode == BtMode::kMode2;
        }
    }
    ESP_LOGW(TAG, "operation=end_link forget=%d result=timeout", int(forget));
    SetStatusLocked(LangString_BT_COMMAND_FAILED);
    return false;
}

// 连接期限不依赖蓝牙页轮询：定时器到期即结清（保留迟到成功宽限），
// 离页期间也不会一直停在连接中。定时器建立失败时仍有离页/进页/轮询检查兜底。
static void ConnectDeadlineTimer(void*) {
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_connect_timer_generation.load() == s_connect_generation &&
        s_snapshot.connection == ConnState::kConnecting && esp_timer_get_time() >= s_connect_deadline_us) {
        ExpireConnectLocked(esp_timer_get_time());
    }
}

static void ArmConnectDeadlineTimer(uint32_t generation) {
    if (s_connect_timer == nullptr) {
        esp_timer_create_args_t args{};
        args.callback = ConnectDeadlineTimer;
        args.name = "bt_connect";
        if (esp_timer_create(&args, &s_connect_timer) != ESP_OK) {
            ESP_LOGW(TAG, "operation=connect stage=deadline_timer result=create_failed");
            s_connect_timer = nullptr;
            return;
        }
    }
    esp_timer_stop(s_connect_timer);
    s_connect_timer_generation.store(generation);
    if (esp_timer_start_once(s_connect_timer, 30000000) != ESP_OK) {
        ESP_LOGW(TAG, "operation=connect stage=deadline_timer result=start_failed");
    }
}

static void Connect(const BtDevice& device) {
    char command[32];
    std::snprintf(command, sizeof(command), "AT+CONNECT=%s\r\n", device.address);
    uint32_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        if (s_mode != BtMode::kMode2) {
            return;
        }
        s_target = device;
        s_connect_deadline_us = esp_timer_get_time() + 30000000;
        s_late_connect_until_us = 0;
        generation = ++s_connect_generation;
        s_snapshot.connection = ConnState::kConnecting;
        SetStatusLocked(LangString_BT_CONNECTING);
        s_reply.notify_all();
    }
    if (!Send(command, "connect")) {
        std::lock_guard<std::mutex> lock(s_mutex);
        ResetLinkLocked();
        ++s_snapshot.revision;
        return;
    }
    ArmConnectDeadlineTimer(generation);
}

void BluetoothConnectDevice(const BtDevice& device) {
    if (device.address[kAddrHexLen] || std::strspn(device.address, "0123456789ABCDEFabcdef") != kAddrHexLen) {
        SetStatus(LangString_BT_COMMAND_FAILED);
        return;
    }
    SubmitCommand([device] {
        bool disconnect;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_mode != BtMode::kMode2 || s_snapshot.connection == ConnState::kConnecting) {
                SetStatusLocked(LangString_BT_BUSY);
                return;
            }
            disconnect = s_snapshot.connection == ConnState::kConnected;
            if (disconnect && strcasecmp(s_target.address, device.address) == 0) {
                SetStatusLocked(LangString_QUICK_CONNECTED);
                return;
            }
        }
        if (!disconnect || EndLink(false)) {
            Connect(device);
        }
    }, TaskDomain::NetworkIo);
}

void BluetoothForgetDevice(const BtDevice& device) {
    const unsigned generation = SdAccessMountGeneration();
    SubmitCommand([device, generation] {
        std::unique_lock<std::mutex> lock(s_mutex);
        if (s_mode != BtMode::kMode2 || s_snapshot.connection == ConnState::kConnecting) {
            SetStatusLocked(LangString_BT_BUSY);
            return;
        }
        if (strcasecmp(s_target.address, device.address) == 0) {
            // 已忘记的设备迟到 CONNECT SUCCESS 不得再被认领并写回清单。
            s_late_connect_until_us = 0;
        }
        // FACT 无地址参数，仅允许清除当前连接的配对。
        if (s_snapshot.connection == ConnState::kConnected && strcasecmp(s_target.address, device.address) == 0) {
            lock.unlock();
            if (!EndLink(true)) {
                return;
            }
            lock.lock();
        }
        QueueDevicesLocked(BtDeviceAction::Remove, device, generation);
    }, TaskDomain::NetworkIo);
}

// SCO 通路对账（后台任务执行，命令顺序与等待与原同步版相同）：
// 开麦 AT+PP=1 → 200ms → AT+BTSCO=1 → 等 SETUP SCO（上限 800ms）；
// 关麦 AT+BTSCO=0 → 200ms → 等 DISC SCO（上限 800ms）→ AT+PP=1 恢复音乐。
// 请求端只改期望状态并投递本任务，语音任务不再被 200ms～约 2 秒的
// 切换等待卡住；采集可先以当前通路开始，SCO 就绪后自动切到耳机麦。
struct VoicePathState {
    bool ready;       // 模式二且已连接
    bool desired;     // 有客户端希望使用耳机麦
    bool sco_up;      // 芯片实际 SCO 状态
    uint32_t generation;
};

static VoicePathState ReadVoicePathStateLocked() {
    return {s_mode == BtMode::kMode2 && s_snapshot.connection == ConnState::kConnected, s_voice_clients != 0,
            s_sco_up, s_voice_generation};
}

static VoicePathState ReadVoicePathState() {
    std::lock_guard<std::mutex> lock(s_mutex);
    return ReadVoicePathStateLocked();
}

// 等 SCO 建立；期望被取消（无人要用麦）或链路失效时提前结束。
// 另一客户端中途加入只会让 desired 保持为真，不打断本次尝试。
static VoicePathState WaitScoUp() {
    std::unique_lock<std::mutex> lock(s_mutex);
    s_reply.wait_for(lock, std::chrono::milliseconds(800), [] {
        const VoicePathState state = ReadVoicePathStateLocked();
        return state.sco_up || !state.desired || !state.ready;
    });
    return ReadVoicePathStateLocked();
}

// 等 SCO 断开；已断开时立即返回。
static VoicePathState WaitScoDown() {
    std::unique_lock<std::mutex> lock(s_mutex);
    if (s_sco_up) {
        s_reply.wait_for(lock, std::chrono::milliseconds(800), [] {
            const VoicePathState state = ReadVoicePathStateLocked();
            return !state.sco_up || !state.ready;
        });
    }
    return ReadVoicePathStateLocked();
}

static void ReconcileVoicePath() {
    for (;;) {
        VoicePathState state;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            state = ReadVoicePathStateLocked();
            // 结束判定与清除 active 在同一临界区完成，避免新请求在
            // 判定后、清除前到达而被合并掉（lost wakeup）。
            // 待機暫停期間不下發 SCO 命令，Resume 後由補對帳喚回。
            if (s_activity == BtActivity::Standby || !state.ready || state.desired == state.sco_up ||
                state.generation == s_voice_failed_generation) {
                s_voice_worker_active = false;
                return;
            }
        }
        if (state.desired) {
            bool sco_requested = false;
            bool established = false;
            if (Send("AT+PP=1\r\n", "audio_prepare")) {
                vTaskDelay(pdMS_TO_TICKS(200));
                const VoicePathState before = ReadVoicePathState();
                if (before.ready && before.desired) {
                    sco_requested = Send("AT+BTSCO=1\r\n", "sco_start");
                    if (sco_requested) {
                        const VoicePathState after = WaitScoUp();
                        established = after.ready && after.desired && after.sco_up;
                        if (!established && after.ready && after.desired) {
                            ESP_LOGW(TAG, "operation=sco_start result=timeout");
                        }
                    }
                }
            }
            if (established) {
                continue;
            }
            // 失败或中途取消：不清除任何客户端持有位（期望保留，
            // 含 WorkBuddy），只标记本代次已失败、等下一次请求再试；
            // 中途有新请求（代次变化）则由循环立即以新期望重试。
            {
                std::lock_guard<std::mutex> lock(s_mutex);
                const VoicePathState now = ReadVoicePathStateLocked();
                if (now.desired && now.generation == state.generation) {
                    s_voice_failed_generation = state.generation;
                }
            }
            if (ReadVoicePathState().ready) {
                if (sco_requested || ReadVoicePathState().sco_up) {
                    Send("AT+BTSCO=0\r\n", "sco_stop");
                    vTaskDelay(pdMS_TO_TICKS(200));
                    if (!WaitScoDown().ready) {
                        continue;
                    }
                }
                // AT+BTSCO=0 发送失败也照样尝试恢复音乐，不因关 SCO
                // 失败而让音乐一直停在暂停状态。
                if (ReadVoicePathState().ready) {
                    Send("AT+PP=1\r\n", "audio_resume");
                }
            }
            continue;
        }
        // 无人要用麦但 SCO 还开着：关 SCO 后恢复音乐。
        const bool sent = Send("AT+BTSCO=0\r\n", "sco_stop");
        if (sent) {
            vTaskDelay(pdMS_TO_TICKS(200));
            const VoicePathState after = WaitScoDown();
            if (after.ready && after.sco_up && !after.desired) {
                ESP_LOGW(TAG, "operation=sco_stop result=timeout");
            }
        }
        const VoicePathState after = ReadVoicePathState();
        if (after.ready && !(after.desired && after.sco_up)) {
            // AT+BTSCO=0 发送失败也照样尝试恢复音乐（同上）。
            // 期望已恢复且 SCO 仍在时不恢复音乐，通路保持建立。
            Send("AT+PP=1\r\n", "audio_resume");
        }
        if (after.ready && !after.desired && after.sco_up && after.generation == state.generation) {
            // 本代次关 SCO 失败：停止自动重试，避免循环下发；
            // 下一次请求或模式/链路变化会重新触发对账。
            std::lock_guard<std::mutex> lock(s_mutex);
            if (s_voice_generation == state.generation) {
                s_voice_failed_generation = state.generation;
            }
        }
    }
}

void BluetoothRequestVoicePath(AudioClient client, bool need_mic) {
    // 非阻塞：只更新期望状态并投递后台对账，立即返回。
    // 未连接模式二时不记录期望（与原行为一致），连接后由客户端再次请求。
    // 待機暫停期間同樣不記錄（上游守衛），喚回後由客戶端再次請求。
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_activity == BtActivity::Standby || s_mode != BtMode::kMode2 ||
        s_snapshot.connection != ConnState::kConnected) {
        return;
    }
    const uint32_t bit = static_cast<uint32_t>(client);
    if (need_mic) {
        s_voice_clients |= bit;
    } else {
        s_voice_clients &= ~bit;
    }
    ++s_voice_generation;
    SetAudioPowerLocked(s_voice_clients != 0);
    s_reply.notify_all();
    if ((s_voice_clients != 0) != s_sco_up) {
        ScheduleVoiceReconcileLocked();
    }
}

bool BluetoothResetModule(std::function<bool()> ready) try {
    return SubmitCommand([ready = std::move(ready)] {
        PowerNeedHold reset(PowerNeed::PeripheralReset);
        if (!ready || !ready()) {
            SetStatus(LangString_BT_PWR_RESET_FAILED);
            return;
        }
        BtMode mode;
        BtDevice device;
        {
            std::lock_guard<std::mutex> lock(s_mutex);
            if (UpgradeInProgressLocked()) {
                SetStatusLocked(LangString_BT_BUSY);
                return;
            }
            device = s_target;
            mode = s_mode.exchange(BtMode::kNone);
            if (mode == BtMode::kNone) {
                mode = BtMode::kMode1;
            }
            s_pending_mode.store(BtMode::kNone);
            s_rx_buffer.clear();
            SetUpgradeLocked(false);
            s_snapshot.scanning = false;
            ResetLinkLocked();
        }
        const auto error = power_hw_bt_power_reset();
        if (error != ESP_OK || !SimpleUart::getInstance().isInitialized()) {
            ESP_LOGE(TAG, "operation=reset result=failed error=%d", int(error));
            SetStatus(LangString_BT_PWR_RESET_FAILED);
            return;
        }
        SetStatus(LangString_BT_PWR_RESET_RECONNECT);
        const bool mode_ready = BluetoothAudio_WaitModeReady(kBluetoothAudioInitWaitMs);
        {
            // 串口先通知音频驱动，再由控制层更新连接状态。
            std::unique_lock<std::mutex> lock(s_mutex);
            if (!mode_ready || !s_reply.wait_for(lock, std::chrono::milliseconds(500), [mode] { return s_mode == mode; })) {
                ESP_LOGE(TAG, "operation=reset stage=mode_restore mode=%u", unsigned(mode));
                SetStatusLocked(LangString_BT_PWR_RESET_FAILED);
                return;
            }
        }
        if (mode == BtMode::kMode2 && device.address[0]) {
            vTaskDelay(pdMS_TO_TICKS(500));
            Connect(device);
        } else {
            SetStatus(LangString_BT_PWR_RESET_OK);
        }
    });
} catch (const std::bad_alloc&) {
    SetStatus(LangString_COMMON_MEMORY_RETRY);
    ESP_LOGE(TAG, "operation=reset stage=submit result=no_memory");
    return false;
}
