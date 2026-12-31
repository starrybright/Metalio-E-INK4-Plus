#pragma once

#include <cstddef>
#include <cstdint>

constexpr uint8_t kKeyKeyButtonsInputReport = 1;    // HID Report Reference 的输入报告类型
constexpr uint8_t kKeyKeyButtonsReportId = 7;       // L2 单字节方向报告编号
constexpr uint8_t kKeyKeyButtonsInvalid = 0xff;     // 不支持的报告

/** @brief 判断 KeyKey Mini/Pro 的 L2 按键输入报告 */
inline bool KeyKeyButtonsIsButtonReport(uint8_t id, uint8_t type) {
    return type == kKeyKeyButtonsInputReport && id == kKeyKeyButtonsReportId;
}

/** @brief 解码 L2 单字节方向报告；0 松开，1 上一页，2 下一页 */
inline uint8_t KeyKeyButtonsDecode(uint8_t report_id, const uint8_t* data, size_t size) {
    if (!data || report_id != kKeyKeyButtonsReportId || size != 1) {
        return kKeyKeyButtonsInvalid;
    }
    return data[0] <= 2 ? data[0] : kKeyKeyButtonsInvalid;
}
