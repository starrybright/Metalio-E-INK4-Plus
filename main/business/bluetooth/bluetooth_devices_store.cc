#include <cJSON.h>
#include <esp_log.h>
#include "bluetooth_devices_store.h"
#include "bluetooth_devices_codec.h"
#include "infra/storage/json_file.h"

static constexpr const char* TAG = "BtDevicesStore";
static constexpr size_t kMaxDevices = 16;
static constexpr size_t kMaxFileBytes = 8 * 1024;

static bool LoadDevices(std::vector<BtDevice>& out) {
    out.clear();
    JsonFileRoot root(nullptr, cJSON_Delete);
    if (!ReadJsonFile(TAG, SD_PATH_BT_AUDIO_DEVICES, kMaxFileBytes, root)) {
        return false;
    }
    if (!root) {
        return true;
    }
    // 逐笔容错：一笔坏记录只跳过该笔，不让整份清单读不出、更新全被挡。
    size_t skipped = 0;
    if (!BluetoothParseSavedDevices(root.get(), out, kMaxDevices, &skipped)) {
        ESP_LOGE(TAG, "operation=load stage=structure result=unsupported");
        return false;
    }
    if (skipped != 0) {
        ESP_LOGW(TAG, "operation=load result=partial skipped=%u kept=%u", static_cast<unsigned>(skipped),
                 static_cast<unsigned>(out.size()));
    }
    return true;
}

static bool SaveDevices(const std::vector<BtDevice>& list) {
    JsonFileRoot root(BluetoothBuildSavedDevicesJson(list), cJSON_Delete);
    if (!root) {
        ESP_LOGE(TAG, "operation=save stage=json result=no_memory");
        return false;
    }
    return WriteJsonFile(TAG, SD_PATH_SETTINGS, SD_PATH_BT_AUDIO_DEVICES, root.get());
}

bool BluetoothUpdateDevices(BtDeviceAction action, const BtDevice& device, unsigned generation,
                            std::vector<BtDevice>& devices) {
    SdAccessTransaction access;
    if (!access || generation != SdAccessMountGeneration()) {
        ESP_LOGW(TAG, "operation=devices result=media_unavailable");
        return false;
    }
    if (!LoadDevices(devices)) {
        return false;
    }
    if (action == BtDeviceAction::Load) {
        return true;
    }
    // 写回只包含读出的好记录加本次变更，坏记录在此被清掉、好记录不遗失。
    const bool changed = action == BtDeviceAction::Remove
                             ? BluetoothRemoveDevice(devices, device)
                             : BluetoothRememberDevice(devices, device, kMaxDevices);
    if (!changed) {
        return true;
    }
    return SaveDevices(devices);
}
