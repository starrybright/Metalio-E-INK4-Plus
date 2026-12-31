#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <psa/crypto.h>
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/audio/bluetooth/bluetooth_audio.h"
#include "boards/common/audio/bluetooth/bt_chip_ota.h"
#include "boards/common/board/board.h"
#include "boards/common/input/input.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "boards/common/storage/sd_access.h"
#include "infra/network/endpoints/api_endpoints.h"
#include "infra/network/http/http_download_file.h"
#include "infra/storage/sd_paths.h"
#include "infra/tasks/task_create.h"
#include "sysmgmt/audio/audio_runtime.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "sysmgmt/power/standby_presentation.h"
#include "sysmgmt/system_control.h"
#include "sysmgmt/system_notice.h"
#include "sysmgmt/system_state.h"
#include "sysmgmt/update/bt_chip_update.h"
#include "sysmgmt/update/firmware_update.h"
#include "sysmgmt/update/update_presentation.h"

static constexpr const char* TAG = "BtChipUpdate";
static constexpr const char* kPackagePath = SD_PATH_BT_OTA_FIRMWARE;
static constexpr uint32_t kTaskStackBytes = 8192;  // HTTP 与 SD 读写，需内部 RAM 栈
static constexpr int kVersionWaitMs = 1500;        // 等待版本查询应答
static constexpr int kAudioStopTimeoutMs = 30000;  // 等待音频任务退出
static constexpr int kVersionQueryAttempts = 20;   // 串口事务忙时重试版本查询
static constexpr int kQueryTimeoutMs = 15000;      // 版本接口整体超时
static constexpr size_t kHashChunkBytes = 4096;    // SD 卡回读分块大小

using BtVersion = std::array<unsigned, 3>;
static constexpr BtVersion kVersionFloor{1, 1, 2};  // 即 1.12，芯片当前固件须不低于此版本才支持升级

struct BtChipFirmwareInfo {
    std::string version;
    std::string url;
    std::array<unsigned char, 32> sha256;
    unsigned size = 0;  // 整包字节数
};

static std::atomic<bool> s_busy{false};

static bool ParseVersion(const char* text, BtVersion& version) {
    if (*text == 'V' || *text == 'v') {
        ++text;
    }
    version = {};
    const char* end = text + std::strlen(text);
    for (size_t i = 0; i < version.size(); ++i) {
        const auto [next, error] = std::from_chars(text, end, version[i]);
        if (error != std::errc{} || next - text > 4) {
            return false;
        }
        if (next == end) {
            // 芯片两位次版本号按十位、个位拆分，V1.12 与 1.1.2 等价。
            if (i == 1 && next - text == 2) {
                version[2] = version[1] % 10;
                version[1] /= 10;
            }
            return i >= 1;
        }
        if (*next != '.') {
            return false;
        }
        text = next + 1;
    }
    return false;
}

static bool ReadCurrentVersion(char* version, size_t capacity) {
    esp_err_t err = ESP_ERR_TIMEOUT;
    for (int attempt = 0; attempt < kVersionQueryAttempts && err == ESP_ERR_TIMEOUT; ++attempt) {
        if (attempt > 0) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        err = BluetoothAudio_QueryVersion();
    }
    if (err != ESP_OK) {
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + int64_t(kVersionWaitMs) * 1000;
    while (!BluetoothAudio_GetVersion(version, capacity)) {
        if (esp_timer_get_time() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return true;
}

static bool ParseFirmware(const cJSON* firmware, const cJSON* url, BtChipFirmwareInfo& out) {
    const auto text = [firmware](const char* key) {
        return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(firmware, key));
    };
    const char* version = text("version");
    const char* size = text("fileSize");
    const char* hash = text("fileSha256");
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(firmware, "enabled")) || !version ||
        !cJSON_IsString(url) || std::strncmp(url->valuestring, "https://", 8) != 0 ||
        !size || std::strlen(size) > 9 || !hash || std::strlen(hash) != 2 * out.sha256.size()) {
        return false;
    }
    const auto length = std::from_chars(size, size + std::strlen(size), out.size);
    if (length.ec != std::errc{} || *length.ptr != '\0' || out.size == 0) {
        return false;
    }
    for (auto& byte : out.sha256) {
        const auto parsed = std::from_chars(hash, hash + 2, byte, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != hash + 2) {
            return false;
        }
        hash += 2;
    }
    out.version = version;
    out.url = url->valuestring;
    return true;
}

/**
 * @brief 查询最新蓝牙芯片固件
 * @return nullptr 表示成功，否则为提示文案
 */
static const char* QueryLatest(BtChipFirmwareInfo& latest) {
    auto& board = Board::GetInstance();
    if (!board.IsNetworkReady() && !board.EnsureNetworkReady(5000)) {
        ESP_LOGW(TAG, "operation=query result=no_network");
        return LangString_BT_OTA_CHECK_FAILED;
    }
    auto network = board.GetNetwork();
    auto http = network ? network->CreateHttp(0) : nullptr;
    if (!http) {
        ESP_LOGE(TAG, "operation=query result=http_unavailable");
        return LangString_BT_OTA_CHECK_FAILED;
    }
    http->SetHeader("Accept", "application/json");
    http->SetHeader("Cache-Control", "no-cache");
    http->SetHeader("Connection", "close");
    http->SetTimeout(kQueryTimeoutMs);
    http->SetRequestDeadline(esp_timer_get_time() + int64_t(kQueryTimeoutMs) * 1000);
    if (!http->Open("GET", kApiBtOtaUrl)) {
        ESP_LOGW(TAG, "operation=query result=connect_failed");
        return LangString_BT_OTA_CHECK_FAILED;
    }
    const int status = http->GetStatusCode();
    const std::string reply = status == 200 ? http->ReadAll() : std::string();
    http->Close();
    if (status != 200) {
        ESP_LOGW(TAG, "operation=query result=http_error status=%d", status);
        return LangString_BT_OTA_CHECK_FAILED;
    }
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> root(cJSON_Parse(reply.c_str()), cJSON_Delete);
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root.get(), "code");
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root.get(), "data");
    if (!cJSON_IsNumber(code) || code->valuedouble != 0 || !cJSON_IsObject(data)) {
        ESP_LOGW(TAG, "operation=query result=invalid_response");
        return LangString_BT_OTA_CHECK_FAILED;
    }
    const auto* firmware = cJSON_GetObjectItemCaseSensitive(data, "latestFirmware");
    const auto* url = cJSON_GetObjectItemCaseSensitive(data, "firmwareUrl");
    if (cJSON_IsNull(firmware) && cJSON_IsNull(url)) {
        ESP_LOGI(TAG, "operation=query result=no_firmware");
        return LangString_BT_OTA_NO_FIRMWARE;
    }
    if (!ParseFirmware(firmware, url, latest)) {
        ESP_LOGW(TAG, "operation=query result=invalid_firmware_info");
        return LangString_BT_OTA_INFO_INVALID;
    }
    return nullptr;
}

static bool StopAudio() {
    auto& audio = AudioRuntime::GetInstance();
    audio.StopIfRunning();
    const int64_t deadline = esp_timer_get_time() + int64_t(kAudioStopTimeoutMs) * 1000;
    while (audio.HasWork()) {
        if (esp_timer_get_time() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return true;
}

// 通用下载器只警告元数据差异，写芯片前必须校验落盘文件。
static bool VerifyPackage(const BtChipFirmwareInfo& firmware) {
    std::unique_ptr<FILE, decltype(&fclose)> file(fopen(kPackagePath, "rb"), fclose);
    std::unique_ptr<uint8_t[]> chunk(new (std::nothrow) uint8_t[kHashChunkBytes]);
    if (!file || !chunk) {
        ESP_LOGE(TAG, "operation=verify result=%s", file ? "no_memory" : "open_failed");
        return false;
    }
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    auto status = psa_hash_setup(&hash, PSA_ALG_SHA_256);
    size_t total = 0;
    while (status == PSA_SUCCESS && total <= firmware.size) {
        const size_t count = fread(chunk.get(), 1, kHashChunkBytes, file.get());
        if (count == 0) {
            break;
        }
        total += count;
        status = psa_hash_update(&hash, chunk.get(), count);
    }
    const bool complete = !ferror(file.get()) && total == firmware.size;
    if (complete && status == PSA_SUCCESS) {
        status = psa_hash_verify(&hash, firmware.sha256.data(), firmware.sha256.size());
    }
    psa_hash_abort(&hash);
    if (!complete || status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "operation=verify bytes=%zu expected=%u read_error=%d hash_status=%d",
                 total, firmware.size, ferror(file.get()), int(status));
        return false;
    }
    return true;
}

static void RemovePackage() {
    if (unlink(kPackagePath) != 0) {
        ESP_LOGW(TAG, "operation=upgrade stage=remove_package errno=%d", errno);
    }
}

static const char* DownloadPackage(const BtChipFirmwareInfo& firmware) {
    std::string error;
    if (!DownloadHttpToFile(firmware.url.c_str(), kPackagePath, nullptr, firmware.size,
                            [](int percent, void*) { OtaUpgradeScreen::SetProgress(percent); }, nullptr, error,
                            nullptr, nullptr, HttpDownloadIdentity::Anonymous)) {
        // 下载器仅返回本地语言资源中的错误提示。
        ESP_LOGW(TAG, "operation=download result=failed reason=%s", error.c_str());
        return LangString_BT_OTA_DOWNLOAD_FAILED;
    }
    if (!VerifyPackage(firmware)) {
        RemovePackage();
        return LangString_BT_OTA_FILE_INVALID;
    }
    return nullptr;
}

static void FlashPackage() {
    const auto result = BtChipOta_Run(kPackagePath, OtaUpgradeScreen::SetProgress);
    RemovePackage();
    if (result == BtChipOtaError::None) {
        OtaUpgradeScreen::SetHint(LangString_OTA_SUCCESS_REBOOT);
        vTaskDelay(pdMS_TO_TICKS(1200));
    } else {
        ESP_LOGE(TAG, "upgrade failed stage=%s", BtChipOta_ErrorName(result));
        OtaUpgradeScreen::SetHint(LangString_UPGRADE_FAILED);
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

// 返回静态提示文案，由任务在释放存储和关闭升级页后显示。
const char* BtChipUpdate::CheckAndUpgrade(Stage& stage) {
    if (!kApiBtOtaUrl[0]) {
        return LangString_COMMON_SERVICE_UNCONFIGURED;
    }
    if (!SdCardManager::GetInstance().IsMounted()) {
        return LangString_BOOK_STORAGE_UNAVAIL;
    }
    PowerNeedHold power(PowerNeed::OtaDownload);
    char current[48];
    BtVersion current_version;
    if (!ReadCurrentVersion(current, sizeof(current)) || !ParseVersion(current, current_version)) {
        ESP_LOGW(TAG, "operation=check result=unknown_current_version");
        return LangString_BT_OTA_VERSION_UNKNOWN;
    }
    if (current_version < kVersionFloor) {
        return LangString_BT_OTA_VERSION_TOO_LOW;
    }
    BtChipFirmwareInfo latest;
    BtVersion next_version;
    if (const char* error = QueryLatest(latest)) {
        return error;
    }
    if (!ParseVersion(latest.version.c_str(), next_version)) {
        ESP_LOGW(TAG, "operation=check result=invalid_next_version");
        return LangString_BT_OTA_INFO_INVALID;
    }
    ESP_LOGI(TAG, "operation=check current=%s next=%s", current, latest.version.c_str());
    if (next_version <= current_version) {
        return LangString_OTA_ALREADY_LATEST;
    }
    if (FirmwareUpdate::GetInstance().IsBusy() || SystemState::GetInstance().Phase() == SystemPhase::Restarting) {
        return nullptr;
    }
    const auto choice = OtaConfirmDialog::ShowBlocking(current, latest.version.c_str(), OtaConfirmDialog::Mode::About);
    if (choice != OtaConfirmDialog::Choice::Upgrade) {
        return nullptr;
    }
    if (!StopAudio()) {
        ESP_LOGW(TAG, "operation=prepare stage=audio result=busy");
        return LangString_UPGRADE_FAILED;
    }

    InputSamplingPause touch_pause;
    SdAccessTransaction storage;
    if (!storage) {
        return LangString_BOOK_STORAGE_UNAVAIL;
    }
    if (!SystemState::GetInstance().BeginUpdate()) {
        ESP_LOGW(TAG, "operation=prepare result=lifecycle_changed");
        return nullptr;
    }
    stage = Stage::Downloading;
    if (!OtaUpgradeScreen::Show(current, latest.version.c_str())) {
        ESP_LOGW(TAG, "upgrade UI show incomplete; continuing with keys locked");
    }
    OtaUpgradeScreen::SetHint(LangString_BT_OTA_DOWNLOADING);
    if (const char* error = DownloadPackage(latest)) {
        return error;
    }
    OtaUpgradeScreen::SetProgress(0);
    OtaUpgradeScreen::SetHint(LangString_OTA_HINT);
    stage = Stage::Flashing;
    FlashPackage();
    return nullptr;
}

// SD 卡升級（主路徑）：晶片 V1.03 低於聯網門檻、聯網端點為空時唯一升級路。
void BtChipUpdate::CheckAndUpgradeSd(bool manual) {
    const char* path = kPackagePath;
    struct stat st{};
    if (!SdCardManager::GetInstance().IsMounted() || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        ESP_LOGI(TAG, "operation=check_sd result=no_package");
        if (manual) {
            OtaConfirmDialog::ShowMissingPackageNotice();
        }
        return;
    }
    if (!BtChipOta_ValidateFile(path, nullptr)) {
        UiShowSystemAlert(LangString_ERROR, LangString_BT_OTA_FILE_INVALID, "circle_xmark");
        return;
    }
    char version[48];
    if (!ReadCurrentVersion(version, sizeof(version))) {
        std::snprintf(version, sizeof(version), "%s", "—");
    }
    if (FirmwareUpdate::GetInstance().IsBusy() || SystemState::GetInstance().Phase() == SystemPhase::Restarting) {
        return;
    }
    const auto choice = OtaConfirmDialog::ShowBlocking(version, "", OtaConfirmDialog::Mode::BtSd);
    if (choice != OtaConfirmDialog::Choice::Upgrade) {
        ESP_LOGI(TAG, "upgrade not confirmed choice=%d", int(choice));
        return;
    }

    PowerNeedHold power(PowerNeed::OtaDownload);
    if (!StopAudio()) {
        ESP_LOGW(TAG, "operation=prepare_sd stage=audio result=busy");
        OtaConfirmDialog::Dismiss();  // 釋放確認框交接 backdrop
        UiShowSystemAlert(LangString_ERROR, LangString_UPGRADE_FAILED, "circle_xmark");
        return;
    }
    InputSamplingPause touch_pause;
    if (!SystemState::GetInstance().BeginUpdate()) {
        ESP_LOGW(TAG, "operation=prepare_sd result=lifecycle_changed");
        OtaConfirmDialog::Dismiss();
        return;
    }
    if (!OtaUpgradeScreen::Show(version, "")) {
        ESP_LOGW(TAG, "upgrade UI show incomplete; continuing with keys locked");
    }
    OtaUpgradeScreen::SetProgress(0);

    const BtChipOtaError error = BtChipOta_Run(path, [](int percent) { OtaUpgradeScreen::SetProgress(percent); });
    if (error == BtChipOtaError::None) {
        OtaUpgradeScreen::SetProgress(100);
        OtaUpgradeScreen::SetHint(LangString_OTA_SUCCESS_REBOOT);
        vTaskDelay(pdMS_TO_TICKS(1200));
        if (unlink(path) != 0) {
            ESP_LOGW(TAG, "failed to remove %s: errno=%d", path, errno);
        }
    } else {
        ESP_LOGE(TAG, "upgrade failed stage=%s", BtChipOta_ErrorName(error));
        OtaUpgradeScreen::SetHint(LangString_UPGRADE_FAILED);
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
    // 芯片可能仍停在 OTA 模式，整机重启后由开机流程复位蓝牙芯片并重新下发模式
    SystemRequestReboot();
}

/** @brief 开机时芯片先复位并配置模式，结束后才能可靠应答版本查询和进入 OTA */
static void PrepareBootCheck() {
    BluetoothAudio_WaitModeReady(kBluetoothAudioInitWaitMs);
    while (StandbyPresentation::IsActive()) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    for (int attempt = 0; attempt < kVersionQueryAttempts; ++attempt) {
        if (BluetoothAudio_QueryVersion() != ESP_ERR_TIMEOUT) {
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void BtChipUpdate::UpdateTask(void* argument) {
    const auto source = static_cast<Source>(reinterpret_cast<intptr_t>(argument));
    if (source != Source::Online) {
        if (source == Source::SdBoot) {
            PrepareBootCheck();
        } else {
            BluetoothAudio_QueryVersion();
        }
        CheckAndUpgradeSd(source == Source::SdManual);
        s_busy.store(false, std::memory_order_release);
        vTaskDelete(nullptr);
        return;
    }
    Stage stage = Stage::Checking;
    const char* notice;
    try {
        notice = CheckAndUpgrade(stage);
    } catch (const std::bad_alloc&) {
        ESP_LOGE(TAG, "operation=upgrade result=no_memory stage=%d", int(stage));
        notice = LangString_UPGRADE_FAILED;
    }
    if (stage == Stage::Flashing) {
        // 写入开始后即使失败也须重启，避免芯片停留在 OTA 模式。
        SystemRequestReboot();
    } else {
        if (stage == Stage::Downloading) {
            OtaUpgradeScreen::Dismiss();
            SystemState::GetInstance().EndUpdate();
        }
        if (notice) {
            OtaConfirmDialog::ShowNotice(notice);
        }
    }
    s_busy.store(false, std::memory_order_release);
    vTaskDelete(nullptr);
}

bool BtChipUpdate::IsVersionTooLow(const char* current) {
    BtVersion version;
    return current && ParseVersion(current, version) && version < kVersionFloor;
}

bool BtChipUpdate::IsBusy() {
    return s_busy.load(std::memory_order_acquire);
}

bool BtChipUpdate::RequestOnline() {
    return StartTask(Source::Online);
}

bool BtChipUpdate::RequestFromSd() {
    return StartTask(Source::SdManual);
}

bool BtChipUpdate::RequestOnBoot() {
    struct stat st{};
    if (!SdCardManager::GetInstance().IsMounted() || stat(kPackagePath, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    return StartTask(Source::SdBoot);
}

bool BtChipUpdate::StartTask(Source source) {
    bool idle = false;
    if (!s_busy.compare_exchange_strong(idle, true, std::memory_order_acq_rel)) {
        return false;
    }
    if (FirmwareCreateTask(UpdateTask, "bt_chip_update", kTaskStackBytes,
                           reinterpret_cast<void*>(static_cast<intptr_t>(source)), 5, nullptr, tskNO_AFFINITY, 0) !=
        pdPASS) {
        ESP_LOGE(TAG, "operation=request result=task_create_failed");
        s_busy.store(false, std::memory_order_release);
        return false;
    }
    return true;
}
