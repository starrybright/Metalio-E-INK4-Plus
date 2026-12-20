#pragma once

#include <algorithm>
#include <cstring>
#include <strings.h>
#include <vector>
#include <cJSON.h>
#include "bluetooth_control.h"

// 已保存蓝牙设备 JSON 的纯逻辑编解码（供主机测试，不碰 SD）。
//
// 容错原则：单笔记录损坏只跳过该笔，其余好记录照常读出，后续写回也
// 只写好记录，不因一笔坏数据让整份清单无法读取或更新。只有结构层级
// 无法辨认时才整体失败：根不是对象、version 是数值且不等于 1（未来
// 格式，写回会降级丢数据）、devices 存在但不是数组。version 缺失或
// 类型损坏、devices 缺失则按空/可读处理，记录本身仍可辨认。

/** @brief 不截断 UTF-8 字符且不超过字节预算的前缀长度。 */
inline size_t BluetoothUtf8PrefixLength(const char* text, size_t max_bytes) {
    size_t length = std::strlen(text);
    if (length <= max_bytes) {
        return length;
    }
    length = max_bytes;
    while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xc0) == 0x80) {
        --length;
    }
    return length;
}

/**
 * @brief 解析已保存设备清单，逐笔跳过坏记录（地址不合法、非对象、重复、
 *        超出上限）；名称类型损坏时保留地址并清空名称，过长时按 UTF-8 截断。
 * @param skipped 非空时回填跳过的记录数。
 * @return false 仅结构层级无法辨认（见文件头说明）。
 */
inline bool BluetoothParseSavedDevices(const cJSON* root, std::vector<BtDevice>& out, size_t max_devices,
                                       size_t* skipped = nullptr) {
    out.clear();
    if (skipped != nullptr) {
        *skipped = 0;
    }
    if (!cJSON_IsObject(root)) {
        return false;
    }
    const cJSON* version = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (cJSON_IsNumber(version) && version->valuedouble != 1) {
        return false;
    }
    const cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "devices");
    if (items == nullptr) {
        return true;
    }
    if (!cJSON_IsArray(items)) {
        return false;
    }
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, items) {
        const cJSON* address = cJSON_IsObject(item) ? cJSON_GetObjectItemCaseSensitive(item, "address") : nullptr;
        if (!cJSON_IsString(address) || std::strlen(address->valuestring) != kAddrHexLen ||
            std::strspn(address->valuestring, "0123456789ABCDEFabcdef") != kAddrHexLen ||
            out.size() >= max_devices ||
            std::any_of(out.begin(), out.end(), [&](const BtDevice& entry) {
                return strcasecmp(entry.address, address->valuestring) == 0;
            })) {
            if (skipped != nullptr) {
                ++*skipped;
            }
            continue;
        }
        BtDevice device{};
        std::memcpy(device.address, address->valuestring, sizeof(device.address));
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(item, "name");
        if (cJSON_IsString(name)) {
            const size_t length = BluetoothUtf8PrefixLength(name->valuestring, sizeof(device.name) - 1);
            std::memcpy(device.name, name->valuestring, length);
            device.name[length] = '\0';
        }
        out.push_back(device);
    }
    return true;
}

/** @brief 把设备清单建成 JSON 对象（调用方负责 cJSON_Delete），失败返回 nullptr。 */
inline cJSON* BluetoothBuildSavedDevicesJson(const std::vector<BtDevice>& list) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return nullptr;
    }
    cJSON* items = cJSON_AddArrayToObject(root, "devices");
    if (!cJSON_AddNumberToObject(root, "version", 1) || items == nullptr) {
        cJSON_Delete(root);
        return nullptr;
    }
    for (const BtDevice& device : list) {
        cJSON* item = cJSON_CreateObject();
        if (item == nullptr || !cJSON_AddItemToArray(items, item)) {
            cJSON_Delete(item);
            cJSON_Delete(root);
            return nullptr;
        }
        if (!cJSON_AddStringToObject(item, "address", device.address) ||
            !cJSON_AddStringToObject(item, "name", device.name)) {
            cJSON_Delete(root);
            return nullptr;
        }
    }
    return root;
}

/**
 * @brief 把设备记到清单最前（已存在则更新名称并提前），超出上限淘汰最旧一笔。
 * @return 清单是否发生变化；无变化时调用方不必写回。
 */
inline bool BluetoothRememberDevice(std::vector<BtDevice>& devices, const BtDevice& device, size_t max_devices) {
    const auto found = std::find_if(devices.begin(), devices.end(), [&](const BtDevice& entry) {
        return strcasecmp(entry.address, device.address) == 0;
    });
    if (found != devices.end()) {
        const bool name_changed = device.name[0] != '\0' && std::strcmp(found->name, device.name) != 0;
        if (!name_changed && found == devices.begin()) {
            return false;
        }
        if (name_changed) {
            *found = device;
        }
        std::rotate(devices.begin(), found, found + 1);
        return true;
    }
    if (devices.size() >= max_devices && !devices.empty()) {
        devices.pop_back();
    }
    devices.insert(devices.begin(), device);
    return true;
}

/** @brief 从清单移除设备（地址不分大小写），回传清单是否发生变化。 */
inline bool BluetoothRemoveDevice(std::vector<BtDevice>& devices, const BtDevice& device) {
    const auto found = std::find_if(devices.begin(), devices.end(), [&](const BtDevice& entry) {
        return strcasecmp(entry.address, device.address) == 0;
    });
    if (found == devices.end()) {
        return false;
    }
    devices.erase(found);
    return true;
}
