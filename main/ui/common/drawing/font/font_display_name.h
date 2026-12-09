#pragma once

// 閱讀字型顯示名稱與 EF 字號步進的純函式（89.23 EF 選字型改善）。
//
// 背景：EF（epdfont）卡片字號由檔名慣例 `*{family}_{size}_{bpp}.ef`
// 解析名義字號，卡片主標維持檔名基底；向量字型（TTF/OTF）則讀 name
// table 的在地化家族名。本檔不依賴 LVGL/ESP/FreeType，供主機測試覆蓋
// 檔名解析、同族步進與名稱挑選邏輯；裝置端讀檔（FreeType 掃描 name
// table）只負責把原始記錄解碼成 SfntNameRecord 後交給本檔挑選。

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// ---------- EF 檔名解析 ----------

struct EfNameParts {
    bool valid = false;      // 符合 _{size}_{bpp}.ef 慣例
    std::string family;      // _{size} 之前的檔名基底（保留原大小寫）
    int size = 0;            // 名義字號（px）
    int bpp = 0;             // 灰階位元數
};

inline bool EfNameEndsWithEf(const std::string& name) {
    if (name.size() < 3) {
        return false;
    }
    const size_t n = name.size();
    return name[n - 3] == '.' && (name[n - 2] == 'e' || name[n - 2] == 'E') &&
           (name[n - 1] == 'f' || name[n - 1] == 'F');
}

// 原廠備用檔名 font_misans_regular_25_2.ef 與統一命名 misans_25_2.ef
// 內容相同（89.24 字型包兩者皆附）；清單同時存在兩檔時隱藏原廠長名卡，
// 避免同字型同字號出現兩張卡。備用回退走路徑常數，不受清單隱藏影響。
inline bool IsFactoryAltDuplicate(const std::string& file, bool misans25_present) {
    if (!misans25_present) {
        return false;
    }
    const size_t slash = file.find_last_of('/');
    const std::string name = slash == std::string::npos ? file : file.substr(slash + 1);
    const char* kFactoryAlt = "font_misans_regular_25_2.ef";
    if (name.size() != std::string(kFactoryAlt).size()) {
        return false;
    }
    for (size_t i = 0; i < name.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(name[i])) != kFactoryAlt[i]) {
            return false;
        }
    }
    return true;
}

inline bool EfNameParseUint(const std::string& text, int* out) {
    if (text.empty() || text.size() > 4) {
        return false;
    }
    int value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + (c - '0');
    }
    if (value <= 0) {
        return false;
    }
    if (out) {
        *out = value;
    }
    return true;
}

// 解析 EF 檔名（可含路徑或僅檔名）：取最後兩個底線段 _{size}_{bpp}。
inline EfNameParts ParseEfFileName(const std::string& file) {
    EfNameParts parts;
    const size_t slash = file.find_last_of('/');
    const std::string name = slash == std::string::npos ? file : file.substr(slash + 1);
    if (!EfNameEndsWithEf(name)) {
        return parts;
    }
    const std::string stem = name.substr(0, name.size() - 3);
    const size_t bpp_us = stem.rfind('_');
    if (bpp_us == std::string::npos || bpp_us == 0) {
        return parts;
    }
    int bpp = 0;
    if (!EfNameParseUint(stem.substr(bpp_us + 1), &bpp)) {
        return parts;
    }
    const size_t size_us = stem.rfind('_', bpp_us - 1);
    if (size_us == std::string::npos || size_us == 0) {
        return parts;
    }
    int size = 0;
    if (!EfNameParseUint(stem.substr(size_us + 1, bpp_us - size_us - 1), &size)) {
        return parts;
    }
    parts.family = stem.substr(0, size_us);
    if (parts.family.empty()) {
        return EfNameParts{};
    }
    parts.size = size;
    parts.bpp = bpp;
    parts.valid = true;
    return parts;
}

// EF 名義字號：檔名解析成功用解析值，失敗回退呼叫端給的備援（line_height）。
inline int EfNominalSize(const std::string& file, int fallback) {
    const EfNameParts parts = ParseEfFileName(file);
    return parts.valid ? parts.size : fallback;
}

inline std::string EfNameLower(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// EF 卡片主標：檔名基底（去掉 _{size}_{bpp}.ef 後綴）；解析失敗顯示去副檔名基底。
// EF 名稱維持現狀不做中文對映（89.23 定案）。
inline std::string EfDisplayBaseName(const std::string& file) {
    const size_t slash = file.find_last_of('/');
    const std::string name = slash == std::string::npos ? file : file.substr(slash + 1);
    const EfNameParts parts = ParseEfFileName(name);
    if (parts.valid) {
        return parts.family;
    }
    if (EfNameEndsWithEf(name)) {
        return name.substr(0, name.size() - 3);
    }
    const size_t dot = name.rfind('.');
    return dot == std::string::npos ? name : name.substr(0, dot);
}

// ---------- EF 同族步進 ----------

struct EfFamilyEntry {
    int index = -1;  // 在 files 中的下标
    int size = 0;    // 名義字號
};

// 與 files[current_index] 同字族（family 大小寫不敏感相等）且解析成功的
// 條目，依字號升冪、同字號依下标升冪排序。current 解析失敗回空。
inline std::vector<EfFamilyEntry> EfFamilyEntries(const std::vector<std::string>& files, int current_index) {
    std::vector<EfFamilyEntry> out;
    if (current_index < 0 || current_index >= static_cast<int>(files.size())) {
        return out;
    }
    const EfNameParts current = ParseEfFileName(files[static_cast<size_t>(current_index)]);
    if (!current.valid) {
        return out;
    }
    const std::string family_lower = EfNameLower(current.family);
    for (int i = 0; i < static_cast<int>(files.size()); ++i) {
        const EfNameParts parts = ParseEfFileName(files[static_cast<size_t>(i)]);
        if (parts.valid && EfNameLower(parts.family) == family_lower) {
            out.push_back({i, parts.size});
        }
    }
    std::sort(out.begin(), out.end(), [](const EfFamilyEntry& a, const EfFamilyEntry& b) {
        return a.size != b.size ? a.size < b.size : a.index < b.index;
    });
    return out;
}

// 同族步進目標下标：direction>0 取下一個較大字號，<0 取上一個較小字號；
// 無目標（邊界、單一尺寸、解析失敗）回 -1。
inline int EfStepTargetIndex(const std::vector<std::string>& files, int current_index, int direction) {
    if (direction == 0) {
        return -1;
    }
    const EfNameParts current = ParseEfFileName(
        current_index >= 0 && current_index < static_cast<int>(files.size())
            ? files[static_cast<size_t>(current_index)]
            : std::string());
    if (!current.valid) {
        return -1;
    }
    const std::vector<EfFamilyEntry> entries = EfFamilyEntries(files, current_index);
    int best = -1;
    int best_size = 0;
    for (const EfFamilyEntry& entry : entries) {
        if (direction > 0 && entry.size > current.size && (best < 0 || entry.size < best_size)) {
            best = entry.index;
            best_size = entry.size;
        }
        if (direction < 0 && entry.size < current.size && (best < 0 || entry.size > best_size)) {
            best = entry.index;
            best_size = entry.size;
        }
    }
    return best;
}

// 以字號值步進（供數值列使用）：sizes 為同族可用字號（任意順序可重複），
// 回傳下一個較大／較小字號，無目標回 -1。
inline int EfStepTargetSize(std::vector<int> sizes, int current_size, int direction) {
    if (direction == 0 || current_size <= 0) {
        return -1;
    }
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    int best = -1;
    for (int size : sizes) {
        if (size <= 0) {
            continue;
        }
        if (direction > 0 && size > current_size && (best < 0 || size < best)) {
            best = size;
        }
        if (direction < 0 && size < current_size && (best < 0 || size > best)) {
            best = size;
        }
    }
    return best;
}

// ---------- SFNT name table 名稱挑選 ----------

struct SfntNameRecord {
    int platform = -1;  // 0 Unicode、1 Macintosh、3 Microsoft
    int encoding = -1;
    int language = -1;  // 平台語言 ID（Microsoft 用 LCID，Mac 用 Mac 語言碼）
    int name_id = -1;   // 16 preferred family、1 family
    std::string utf8;   // 已解碼 UTF-8
};

// UTF-16BE 轉 UTF-8：遇 U+0000 停止，孤立代理以 U+FFFD 取代，奇數尾位元組忽略。
inline std::string Utf16BeToUtf8(const uint8_t* data, size_t length) {
    std::string out;
    if (!data) {
        return out;
    }
    auto append = [&out](uint32_t cp) {
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    };
    for (size_t i = 0; i + 1 < length; i += 2) {
        const uint32_t unit = (static_cast<uint32_t>(data[i]) << 8) | data[i + 1];
        if (unit == 0) {
            break;
        }
        if (unit >= 0xD800 && unit <= 0xDBFF) {
            uint32_t cp = 0xFFFD;
            if (i + 3 < length) {
                const uint32_t low = (static_cast<uint32_t>(data[i + 2]) << 8) | data[i + 3];
                if (low >= 0xDC00 && low <= 0xDFFF) {
                    cp = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
                    i += 2;
                }
            }
            append(cp);
        } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
            append(0xFFFD);
        } else {
            append(unit);
        }
    }
    return out;
}

// 將一筆原始 name 記錄解碼為 UTF-8。支援：Microsoft(3) 編碼 1/10 與
// Unicode(0) 的 UTF-16BE；Macintosh(1) 編碼 0 僅接受純 ASCII（高位元組
// 視為不可靠轉換而跳過）。其餘平台/編碼回 false。
inline bool DecodeSfntNameRecord(int platform, int encoding, int language, int name_id, const uint8_t* data,
                                 size_t length, SfntNameRecord* out) {
    if (!out || !data || length == 0) {
        return false;
    }
    std::string utf8;
    if ((platform == 3 && (encoding == 1 || encoding == 10)) || platform == 0) {
        utf8 = Utf16BeToUtf8(data, length);
    } else if (platform == 1 && encoding == 0) {
        for (size_t i = 0; i < length; ++i) {
            if (data[i] == 0) {
                break;
            }
            if (data[i] >= 0x80) {
                return false;
            }
            utf8.push_back(static_cast<char>(data[i]));
        }
    } else {
        return false;
    }
    if (utf8.empty()) {
        return false;
    }
    out->platform = platform;
    out->encoding = encoding;
    out->language = language;
    out->name_id = name_id;
    out->utf8 = std::move(utf8);
    return true;
}

// 名稱可顯示檢查：合法 UTF-8、無控制字元、去空白後非空、長度不超過 96 位元組。
inline bool IsDisplayableFontName(const std::string& utf8) {
    if (utf8.empty() || utf8.size() > 96) {
        return false;
    }
    size_t i = 0;
    bool any_visible = false;
    while (i < utf8.size()) {
        const uint8_t c = static_cast<uint8_t>(utf8[i]);
        uint32_t cp = 0;
        size_t extra = 0;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0 && c >= 0xC2) {
            cp = c & 0x1F;
            extra = 1;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0F;
            extra = 2;
        } else if ((c & 0xF8) == 0xF0 && c <= 0xF4) {
            cp = c & 0x07;
            extra = 3;
        } else {
            return false;
        }
        if (i + extra >= utf8.size() && extra > 0) {
            return false;
        }
        for (size_t k = 1; k <= extra; ++k) {
            const uint8_t cont = static_cast<uint8_t>(utf8[i + k]);
            if ((cont & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (cont & 0x3F);
        }
        if (cp < 0x20 || cp == 0x7F) {
            return false;
        }
        if (cp > 0x20) {
            any_visible = true;
        }
        i += extra + 1;
    }
    return any_visible;
}

inline std::string TrimFontName(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t')) {
        ++begin;
    }
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
        --end;
    }
    return text.substr(begin, end - begin);
}

inline bool SfntIsZhTw(const SfntNameRecord& record) {
    return (record.platform == 3 && record.language == 0x0404) ||
           (record.platform == 0 && record.language == 0x0404) ||
           (record.platform == 1 && record.language == 19);  // Mac 繁體中文
}

inline bool SfntIsOtherChinese(const SfntNameRecord& record) {
    if (record.platform == 3 || record.platform == 0) {
        return record.language == 0x0804 || record.language == 0x0C04 || record.language == 0x1004 ||
               record.language == 0x1404;
    }
    return record.platform == 1 && record.language == 33;  // Mac 簡體中文
}

// 在地化家族名挑選，優先序：
//   zh-TW nameID 16 → zh-TW nameID 1 → 其他中文 16 → 其他中文 1 →
//   任意語言 16 → 任意語言 1 → FreeType face family_name → 空字串（呼叫端回退檔名）。
// 不可顯示的候選一律跳過。
inline std::string PickLocalizedFamilyName(const std::vector<SfntNameRecord>& records,
                                           const std::string& face_family_name) {
    auto pick = [&records](int tier, int name_id) -> std::string {
        for (const SfntNameRecord& record : records) {
            if (record.name_id != name_id) {
                continue;
            }
            const bool match = tier == 0   ? SfntIsZhTw(record)
                               : tier == 1 ? SfntIsOtherChinese(record)
                                           : true;
            if (!match) {
                continue;
            }
            const std::string trimmed = TrimFontName(record.utf8);
            if (IsDisplayableFontName(trimmed)) {
                return trimmed;
            }
        }
        return std::string();
    };
    for (int tier = 0; tier < 3; ++tier) {
        for (int name_id : {16, 1}) {
            const std::string picked = pick(tier, name_id);
            if (!picked.empty()) {
                return picked;
            }
        }
    }
    const std::string face = TrimFontName(face_family_name);
    return IsDisplayableFontName(face) ? face : std::string();
}
