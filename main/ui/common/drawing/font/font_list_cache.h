#pragma once

// 字型清單中繼資料的持久快取與 SFNT name table 手工解析（89.27）。
//
// 背景：字型清單開啟時需為每個向量字型取在地化家族名、為每個 EF 讀
// line_height。舊路徑以 transient FreeType stream 開 face，每次 stream
// 讀取都 fopen+stat+fseek+fread+fclose，CFF 字型開 face 的多次小讀取在
// SD 上累積成秒級等待；且名稱快取僅 RAM 內、目錄頁快取離開設定即清，
// 每次開清單重掃。本檔提供兩件純函式工具（不依賴 LVGL/ESP/FreeType）：
//   1. SFNT name table 手工解析：只讀 offset table 與 name table 兩段，
//      解析結果交既有 DecodeSfntNameRecord/PickLocalizedFamilyName 挑選，
//      與 FreeType 路徑產出相同記錄。
//   2. 清單快取檔的序列化/解析/查詢：以檔名＋大小＋mtime 為鍵保存向量
//      顯示名與 EF line_height，存於 SD，跨開機命中免重掃。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ui/common/drawing/font/font_display_name.h"

// ---------- SFNT name table 手工解析 ----------

inline uint16_t SfntReadU16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t SfntReadU32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

// 由字型檔頭部（offset table，TTC 時含 ttcf 頭與首個 face offset）找出
// 'name' 表的檔案偏移與長度。header 至少需涵蓋 offset table 與全部表記錄
// （呼叫端先讀 12 位元組取 numTables，再補讀至 12+16*numTables）。
// 成功回 true 並填 offset/length；格式不符回 false（呼叫端回退 FreeType）。
inline bool SfntFindNameTable(const uint8_t* header, size_t header_len, uint32_t* name_offset,
                              uint32_t* name_length) {
    if (!header || !name_offset || !name_length || header_len < 12) {
        return false;
    }
    size_t base = 0;
    if (header[0] == 't' && header[1] == 't' && header[2] == 'c' && header[3] == 'f') {
        // TTC：取第一個 face 的 offset table 位置。
        if (header_len < 16) {
            return false;
        }
        base = SfntReadU32(header + 12);
        if (base + 12 > header_len) {
            return false;
        }
    }
    const uint32_t sfnt_version = SfntReadU32(header + base);
    const bool known_version = sfnt_version == 0x00010000 || sfnt_version == 0x4F54544F /* OTTO */ ||
                               sfnt_version == 0x74727565 /* true */ || sfnt_version == 0x74797031 /* typ1 */;
    if (!known_version) {
        return false;
    }
    const uint16_t num_tables = SfntReadU16(header + base + 4);
    if (num_tables == 0 || num_tables > 256) {
        return false;
    }
    const size_t records_end = base + 12 + static_cast<size_t>(num_tables) * 16;
    if (records_end > header_len) {
        return false;
    }
    for (uint16_t i = 0; i < num_tables; ++i) {
        const uint8_t* record = header + base + 12 + static_cast<size_t>(i) * 16;
        if (record[0] == 'n' && record[1] == 'a' && record[2] == 'm' && record[3] == 'e') {
            const uint32_t offset = SfntReadU32(record + 8);
            const uint32_t length = SfntReadU32(record + 12);
            if (length < 6) {
                return false;
            }
            *name_offset = offset;
            *name_length = length;
            return true;
        }
    }
    return false;
}

// 解析 name table 本體（format 0/1 皆可：只取前段 name records，
// format 1 的 langTag 區段忽略）。逐筆以 DecodeSfntNameRecord 解碼，
// 不可解碼的記錄跳過（與 FreeType 路徑行為一致）。表頭格式異常回 false。
inline bool SfntParseNameTable(const uint8_t* data, size_t length, std::vector<SfntNameRecord>* out) {
    if (!data || !out || length < 6) {
        return false;
    }
    const uint16_t format = SfntReadU16(data);
    if (format > 1) {
        return false;
    }
    const uint16_t count = SfntReadU16(data + 2);
    const uint16_t string_offset = SfntReadU16(data + 4);
    if (count > 4096 || string_offset > length) {
        return false;
    }
    const size_t records_end = 6 + static_cast<size_t>(count) * 12;
    if (records_end > length) {
        return false;
    }
    out->clear();
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* record = data + 6 + static_cast<size_t>(i) * 12;
        const int platform = SfntReadU16(record);
        const int encoding = SfntReadU16(record + 2);
        const int language = SfntReadU16(record + 4);
        const int name_id = SfntReadU16(record + 6);
        const uint16_t str_len = SfntReadU16(record + 8);
        const uint16_t str_off = SfntReadU16(record + 10);
        const size_t begin = static_cast<size_t>(string_offset) + str_off;
        if (str_len == 0 || begin > length || begin + str_len > length) {
            continue;
        }
        SfntNameRecord decoded;
        if (DecodeSfntNameRecord(platform, encoding, language, name_id, data + begin, str_len, &decoded)) {
            out->push_back(std::move(decoded));
        }
    }
    return true;
}

// ---------- 字型清單持久快取 ----------
//
// 檔案格式（UTF-8 文字，每行一筆，tab 分隔）：
//   v1<TAB><kind><TAB><filename><TAB><size><TAB><mtime><TAB><value>
// kind 'V'：向量字型顯示名（value 可為空＝已知無可用名稱，免重試）；
// kind 'E'：EF line_height（value 為十進位整數，-1＝檔頭無效已知）。
// filename 僅檔名不含路徑；含 tab/換行的檔名或值不入快取。

struct FontListCacheEntry {
    char kind = 0;          // 'V' 或 'E'
    std::string file;       // 檔名（不含路徑）
    int64_t size = 0;       // 檔案大小
    int64_t mtime = 0;      // 修改時間
    std::string value;      // V：顯示名；E：line_height 十進位
};

inline bool FontListCacheFieldSafe(const std::string& field) {
    return field.find_first_of("\t\r\n") == std::string::npos;
}

inline bool FontListCacheParseInt64(const std::string& text, int64_t* out) {
    if (text.empty() || text.size() > 20) {
        return false;
    }
    size_t i = 0;
    bool negative = false;
    if (text[0] == '-') {
        negative = true;
        i = 1;
        if (text.size() == 1) {
            return false;
        }
    }
    int64_t value = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        if (c < '0' || c > '9') {
            return false;
        }
        value = value * 10 + (c - '0');
    }
    *out = negative ? -value : value;
    return true;
}

// 解析快取檔內容；格式異常的行跳過（快取損壞自動以可用部分重建）。
inline std::vector<FontListCacheEntry> ParseFontListCache(const std::string& text) {
    std::vector<FontListCacheEntry> entries;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t eol = text.find('\n', pos);
        const size_t line_end = eol == std::string::npos ? text.size() : eol;
        std::string line = text.substr(pos, line_end - pos);
        pos = eol == std::string::npos ? text.size() : eol + 1;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        std::vector<std::string> fields;
        size_t fpos = 0;
        while (true) {
            const size_t tab = line.find('\t', fpos);
            if (tab == std::string::npos) {
                fields.push_back(line.substr(fpos));
                break;
            }
            fields.push_back(line.substr(fpos, tab - fpos));
            fpos = tab + 1;
        }
        if (fields.size() != 6 || fields[0] != "v1" || fields[1].size() != 1 ||
            (fields[1][0] != 'V' && fields[1][0] != 'E') || fields[2].empty() ||
            fields[2].find('/') != std::string::npos) {
            continue;
        }
        FontListCacheEntry entry;
        entry.kind = fields[1][0];
        entry.file = fields[2];
        if (!FontListCacheParseInt64(fields[3], &entry.size) || entry.size < 0 ||
            !FontListCacheParseInt64(fields[4], &entry.mtime)) {
            continue;
        }
        entry.value = fields[5];
        if (entry.kind == 'E') {
            int64_t metric = 0;
            if (!FontListCacheParseInt64(entry.value, &metric) || metric < -1 || metric > 65535) {
                continue;
            }
        }
        entries.push_back(std::move(entry));
    }
    return entries;
}

inline std::string SerializeFontListCache(const std::vector<FontListCacheEntry>& entries) {
    std::string out;
    for (const FontListCacheEntry& entry : entries) {
        if ((entry.kind != 'V' && entry.kind != 'E') || entry.file.empty() ||
            !FontListCacheFieldSafe(entry.file) || !FontListCacheFieldSafe(entry.value) ||
            entry.file.find('/') != std::string::npos) {
            continue;
        }
        out += "v1\t";
        out.push_back(entry.kind);
        out.push_back('\t');
        out += entry.file;
        out.push_back('\t');
        out += std::to_string(entry.size);
        out.push_back('\t');
        out += std::to_string(entry.mtime);
        out.push_back('\t');
        out += entry.value;
        out.push_back('\n');
    }
    return out;
}

// 以 kind＋檔名＋大小＋mtime 查詢；任一不符即未命中（檔案已變更需重取）。
inline const FontListCacheEntry* FontListCacheFind(const std::vector<FontListCacheEntry>& entries, char kind,
                                                   const std::string& file, int64_t size, int64_t mtime) {
    for (const FontListCacheEntry& entry : entries) {
        if (entry.kind == kind && entry.file == file && entry.size == size && entry.mtime == mtime) {
            return &entry;
        }
    }
    return nullptr;
}

// 新增或取代同 kind＋檔名的舊記錄（檔案變更後以新 size/mtime 覆蓋）。
inline void FontListCacheUpsert(std::vector<FontListCacheEntry>* entries, FontListCacheEntry entry) {
    if (!entries || !FontListCacheFieldSafe(entry.file) || !FontListCacheFieldSafe(entry.value)) {
        return;
    }
    for (FontListCacheEntry& existing : *entries) {
        if (existing.kind == entry.kind && existing.file == entry.file) {
            existing = std::move(entry);
            return;
        }
    }
    entries->push_back(std::move(entry));
}

// 僅保留本次掃描實際見到的檔案（seen 以 "kind:file" 為鍵），清掉已刪檔的殘留。
inline void FontListCachePrune(std::vector<FontListCacheEntry>* entries,
                               const std::vector<std::string>& seen_keys) {
    if (!entries) {
        return;
    }
    std::vector<FontListCacheEntry> kept;
    for (const FontListCacheEntry& entry : *entries) {
        const std::string key = std::string(1, entry.kind) + ":" + entry.file;
        for (const std::string& seen : seen_keys) {
            if (seen == key) {
                kept.push_back(entry);
                break;
            }
        }
    }
    *entries = std::move(kept);
}

inline std::string FontListCacheSeenKey(char kind, const std::string& file) {
    return std::string(1, kind) + ":" + file;
}
