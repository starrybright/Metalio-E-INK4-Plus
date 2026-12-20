#pragma once

// 蓝牙芯片固件版本判定（纯逻辑，供主机测试）。
//
// 芯片 AT+GVER 应答形如 "V1.14"，但新版固件可能带修订段或构建后缀，
// 例如 "V1.14.1"、"V1.14-beta"、"V1.15.0+build5"。判定只比较前两段
// （major.minor）：后缀属于同一条版本线，不影响功能是否存在的结论，
// 因此 "V1.14-beta" 视为 1.14。格式不合法（缺段、空后缀、尾随分隔符、
// 数字溢出等）一律视为不满足，避免把无法确认的版本当成支持新命令。
inline bool BluetoothVersionAtLeast(const char* version, unsigned major, unsigned minor) {
    if (version == nullptr || *version != 'V') {
        return false;
    }
    ++version;
    unsigned parts[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        if (*version < '0' || *version > '9') {
            return false;
        }
        while (*version >= '0' && *version <= '9') {
            if (parts[i] > 6553 || (parts[i] == 6553 && *version > '5')) {
                return false;
            }
            parts[i] = parts[i] * 10 + unsigned(*version++ - '0');
        }
        if (i == 0 && *version++ != '.') {
            return false;
        }
    }
    // 修订段：可重复 ".数字"，例如 V1.14.1.2。
    while (*version == '.') {
        ++version;
        if (*version < '0' || *version > '9') {
            return false;
        }
        while (*version >= '0' && *version <= '9') {
            ++version;
        }
    }
    // 构建后缀：[-_+][A-Za-z0-9][A-Za-z0-9._+-]*，且必须以字母数字结尾。
    if (*version == '-' || *version == '_' || *version == '+') {
        ++version;
        const auto is_alnum = [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        };
        if (!is_alnum(*version)) {
            return false;
        }
        char last = '\0';
        while (is_alnum(*version) || *version == '.' || *version == '-' || *version == '_' || *version == '+') {
            last = *version++;
        }
        if (!is_alnum(last)) {
            return false;
        }
    }
    if (*version != '\0') {
        return false;
    }
    return parts[0] > major || (parts[0] == major && parts[1] >= minor);
}
