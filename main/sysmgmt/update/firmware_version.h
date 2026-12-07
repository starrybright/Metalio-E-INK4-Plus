#pragma once

#include <climits>
#include <string>

// 韌體版號解析與比較（純函式，供主機測試直接引用）。

inline bool ReadVersionSegment(const std::string& version, size_t& position, unsigned& value) {
    const size_t begin = position;
    value = 0;
    while (position < version.size() && version[position] >= '0' && version[position] <= '9') {
        const unsigned digit = unsigned(version[position++] - '0');
        if (value > (unsigned(INT_MAX) - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    if (position == begin || (position < version.size() && version[position] != '.')) {
        return false;
    }
    if (position < version.size()) {
        ++position;
        if (position == version.size()) {
            return false;
        }
    }
    return true;
}

inline bool IsValidFirmwareVersion(const std::string& version) {
    size_t position = 0;
    unsigned value = 0;
    if (version.empty()) {
        return false;
    }
    while (position < version.size()) {
        if (!ReadVersionSegment(version, position, value)) {
            return false;
        }
    }
    return true;
}

inline bool FirmwareVersionIsNewer(const std::string& current, const std::string& next, bool& newer) {
    newer = false;
    if (!IsValidFirmwareVersion(current) || !IsValidFirmwareVersion(next)) {
        return false;
    }
    size_t current_position = 0;
    size_t next_position = 0;
    while (current_position < current.size() && next_position < next.size()) {
        unsigned current_value = 0;
        unsigned next_value = 0;
        ReadVersionSegment(current, current_position, current_value);
        ReadVersionSegment(next, next_position, next_value);
        if (current_value != next_value) {
            newer = next_value > current_value;
            return true;
        }
    }
    // 保持已有规则：公共段相等时，段数更多的版本较新。
    newer = next_position < next.size();
    return true;
}

// 推送工具只收到下載 URL；伺服器檔名慣例為 {model}_{version}.bin，
// 由檔名取出新版號，讓推送確認對話方塊能顯示「目前 → 新版」。
// 解析失敗回傳 false，呼叫端維持舊文案（不顯示新版號）。
inline bool ExtractVersionFromFirmwareUrl(const std::string& url, std::string& version_out) {
    std::string path = url;
    const size_t query = path.find_first_of("?#");
    if (query != std::string::npos) {
        path.resize(query);
    }
    const size_t slash = path.rfind('/');
    const std::string filename = slash == std::string::npos ? path : path.substr(slash + 1);
    static constexpr const char* kBinSuffix = ".bin";
    constexpr size_t kBinSuffixLen = 4;
    if (filename.size() <= kBinSuffixLen ||
        filename.compare(filename.size() - kBinSuffixLen, kBinSuffixLen, kBinSuffix) != 0) {
        return false;
    }
    const std::string stem = filename.substr(0, filename.size() - kBinSuffixLen);
    const size_t underscore = stem.rfind('_');
    if (underscore == std::string::npos || underscore + 1 >= stem.size()) {
        return false;
    }
    const std::string candidate = stem.substr(underscore + 1);
    if (!IsValidFirmwareVersion(candidate)) {
        return false;
    }
    version_out = candidate;
    return true;
}
