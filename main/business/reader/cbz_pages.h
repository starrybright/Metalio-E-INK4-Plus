#pragma once

// CBZ page filtering / natural sort / manifest parsing.
// Pure logic, no ESP-IDF dependency, host-testable (tools/tests/test_cbz_pages.cc).

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace cbz_pages {

inline std::string LowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline std::string ExtensionOf(const std::string& name) {
    const size_t slash = name.find_last_of('/');
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) {
        return {};
    }
    return LowerAscii(name.substr(dot));
}

// Image entries kept as pages. Unsupported decoders (webp/gif/bmp/avif) are
// kept so page numbers match the source book; the reader shows an honest
// unsupported-page message instead of silently shifting pages.
inline bool IsPageImageEntry(const std::string& name) {
    if (name.empty() || name.back() == '/') {
        return false;
    }
    const std::string lower = LowerAscii(name);
    if (lower.rfind("__macosx/", 0) == 0 || lower.find("/__macosx/") != std::string::npos) {
        return false;
    }
    const size_t slash = lower.find_last_of('/');
    const std::string base = slash == std::string::npos ? lower : lower.substr(slash + 1);
    // cover.jpg is the server pack's duplicate of page 1 (for cover
    // extraction), not an extra page; in ordinary CBZ it likewise denotes
    // the cover rather than an inner page. Matched on the basename at any
    // depth, like manifest.json above. Only the exact name is excluded:
    // cover.jpeg/png remain pages (they are usually the actual first page).
    if (base.empty() || base[0] == '.' || base == "comicinfo.xml" || base == "thumbs.db" ||
        base == "desktop.ini" || base == "manifest.json" || base == "cover.jpg") {
        return false;
    }
    const std::string ext = ExtensionOf(lower);
    return ext == ".jpg" || ext == ".jpeg" || ext == ".png" || ext == ".webp" || ext == ".gif" ||
           ext == ".bmp" || ext == ".avif";
}

inline bool IsManifestEntry(const std::string& name) {
    const std::string lower = LowerAscii(name);
    return lower == "manifest.json" ||
           (lower.size() > 14 && lower.compare(lower.size() - 14, 14, "/manifest.json") == 0);
}

// Natural order: digit runs compare by value (leading zeros ignored, then
// shorter run first for stability), other bytes case-insensitively.
inline int NaturalCompare(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[j]);
        if (std::isdigit(ca) && std::isdigit(cb)) {
            size_t ia = i, jb = j;
            while (ia < a.size() && std::isdigit(static_cast<unsigned char>(a[ia]))) ++ia;
            while (jb < b.size() && std::isdigit(static_cast<unsigned char>(b[jb]))) ++jb;
            size_t sa = i, sb = j;
            while (sa + 1 < ia && a[sa] == '0') ++sa;
            while (sb + 1 < jb && b[sb] == '0') ++sb;
            const size_t la = ia - sa, lb = jb - sb;
            if (la != lb) return la < lb ? -1 : 1;
            const int cmp = a.compare(sa, la, b, sb, lb);
            if (cmp != 0) return cmp < 0 ? -1 : 1;
            if (ia - i != jb - j) return ia - i < jb - j ? -1 : 1;
            i = ia;
            j = jb;
            continue;
        }
        const int la = std::tolower(ca), lb = std::tolower(cb);
        if (la != lb) return la < lb ? -1 : 1;
        ++i;
        ++j;
    }
    if (i < a.size()) return 1;
    if (j < b.size()) return -1;
    return a.compare(b) < 0 ? -1 : (a.compare(b) > 0 ? 1 : 0);
}

inline std::vector<std::string> SelectPages(std::vector<std::string> entries) {
    std::vector<std::string> pages;
    for (auto& e : entries) {
        if (IsPageImageEntry(e)) {
            pages.push_back(std::move(e));
        }
    }
    std::sort(pages.begin(), pages.end(),
              [](const std::string& a, const std::string& b) { return NaturalCompare(a, b) < 0; });
    return pages;
}

struct Metadata {
    std::string title;
    std::string author;
    std::string series;
    std::string number;  // 集數保持字串（"3.5"、"003" 不轉 int）
    int volume = 0;
    bool has_volume = false;
};

struct Chapter {
    std::string title;
    int page = 1;   // 1-based 起始頁（伺服器契約 chapters[].page）
    int depth = 0;  // 0..6，目錄 UI 縮排
};

struct Manifest {
    bool present = false;
    bool right_to_left = false;
    bool has_direction = false;
    int page_count = 0;
    Metadata metadata;
    std::vector<Chapter> chapters;
};

namespace detail {

// 手寫 JSON 掃描器：只認頂層物件的已知欄位，巢狀值整段跳過。
// 不可用子字串 find 解析 chapters/metadata——章名含
// "readingDirection"/"pageCount" 字樣會污染舊欄位（評估 §4）。
// 容錯：語法錯誤即停，已解析欄位保留；字串跳脫含 \uXXXX
// （含 surrogate pair）轉 UTF-8；欄位長度上限截斷於 UTF-8 邊界。
struct JsonScanner {
    const std::string& s;
    size_t pos = 0;
    explicit JsonScanner(const std::string& text) : s(text) {}

    void SkipSpace() {
        while (pos < s.size() &&
               (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\r' || s[pos] == '\n')) {
            ++pos;
        }
    }
    char Peek() {
        SkipSpace();
        return pos < s.size() ? s[pos] : '\0';
    }
    bool Take(char c) {
        if (Peek() == c) {
            ++pos;
            return true;
        }
        return false;
    }

    static void AppendUtf8(std::string& out, uint32_t cp) {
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
    }

    bool ParseHex4(uint32_t* value) {
        if (pos + 4 > s.size()) {
            return false;
        }
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s[pos++];
            v <<= 4;
            if (c >= '0' && c <= '9') {
                v |= static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                v |= static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        *value = v;
        return true;
    }

    // 解析字串值；max_bytes 為截斷上限（UTF-8 邊界），超出部分
    // 仍完整掃過以維持後續欄位解析。控制字元丟棄。
    bool ParseString(std::string& out, size_t max_bytes) {
        if (!Take('"')) {
            return false;
        }
        out.clear();
        while (pos < s.size()) {
            const unsigned char c = static_cast<unsigned char>(s[pos++]);
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (pos >= s.size()) {
                    return false;
                }
                const char esc = s[pos++];
                char simple = '\0';
                switch (esc) {
                    case '"': simple = '"'; break;
                    case '\\': simple = '\\'; break;
                    case '/': simple = '/'; break;
                    case 'b': simple = '\b'; break;
                    case 'f': simple = '\f'; break;
                    case 'n': simple = '\n'; break;
                    case 'r': simple = '\r'; break;
                    case 't': simple = '\t'; break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!ParseHex4(&cp)) {
                            return false;
                        }
                        if (cp >= 0xD800 && cp <= 0xDBFF && pos + 1 < s.size() &&
                            s[pos] == '\\' && s[pos + 1] == 'u') {
                            const size_t save = pos;
                            pos += 2;
                            uint32_t low = 0;
                            if (ParseHex4(&low) && low >= 0xDC00 && low <= 0xDFFF) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            } else {
                                pos = save;
                                cp = 0xFFFD;
                            }
                        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                            cp = 0xFFFD;
                        }
                        if (cp >= 0x20 && cp != 0x7F) {
                            std::string encoded;
                            AppendUtf8(encoded, cp);
                            if (out.size() + encoded.size() <= max_bytes) {
                                out += encoded;
                            }
                        }
                        continue;
                    }
                    default:
                        return false;
                }
                // 控制字元（\n/\t 等）轉空格，標題顯示不黏字。
                if (out.size() < max_bytes) {
                    out.push_back(simple >= 0x20 ? simple : ' ');
                }
                continue;
            }
            if (c < 0x20) {
                continue;  // 原始控制字元丟棄，不中斷解析
            }
            // UTF-8 多位元組整段複製，不在字元中間截斷。
            size_t extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            if (pos + extra > s.size()) {
                extra = s.size() - pos;
            }
            if (out.size() + 1 + extra <= max_bytes) {
                out.push_back(static_cast<char>(c));
                out.append(s, pos, extra);
            }
            pos += extra;
        }
        return false;
    }

    // 數字 token：回傳整數部分（截斷小數），容許負號與指數寫法。
    bool ParseInt(long* value) {
        SkipSpace();
        const size_t start = pos;
        bool negative = false;
        if (pos < s.size() && (s[pos] == '-' || s[pos] == '+')) {
            negative = s[pos] == '-';
            ++pos;
        }
        long v = 0;
        bool any = false;
        while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
            if (v < 100000000L) {
                v = v * 10 + (s[pos] - '0');
            }
            any = true;
            ++pos;
        }
        if (!any) {
            pos = start;
            return false;
        }
        // 小數/指數部分掃過不取值。
        if (pos < s.size() && s[pos] == '.') {
            ++pos;
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
                ++pos;
            }
        }
        if (pos < s.size() && (s[pos] == 'e' || s[pos] == 'E')) {
            ++pos;
            if (pos < s.size() && (s[pos] == '-' || s[pos] == '+')) {
                ++pos;
            }
            while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos]))) {
                ++pos;
            }
        }
        *value = negative ? -v : v;
        return true;
    }

    bool SkipValue(int depth = 0) {
        if (depth > 32) {
            return false;  // 巢狀過深視為損壞，避免遞迴爆棧
        }
        const char c = Peek();
        if (c == '"') {
            std::string ignored;
            return ParseString(ignored, 0);
        }
        if (c == '{' || c == '[') {
            const char close = c == '{' ? '}' : ']';
            ++pos;
            if (Take(close)) {
                return true;
            }
            for (;;) {
                if (c == '{') {
                    std::string key;
                    if (!ParseString(key, 64) || !Take(':')) {
                        return false;
                    }
                }
                if (!SkipValue(depth + 1)) {
                    return false;
                }
                if (Take(close)) {
                    return true;
                }
                if (!Take(',')) {
                    return false;
                }
            }
        }
        // true/false/null/數字：掃到分隔符為止。
        const size_t start = pos;
        while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
               s[pos] != ' ' && s[pos] != '\t' && s[pos] != '\r' && s[pos] != '\n') {
            ++pos;
        }
        return pos > start;
    }

    // 物件逐欄位回呼；handler 回 false 表示值未消費，由本函數跳過。
    template <typename Handler>
    bool ParseObject(Handler&& handler) {
        if (!Take('{')) {
            return false;
        }
        if (Take('}')) {
            return true;
        }
        for (;;) {
            std::string key;
            if (!ParseString(key, 64) || !Take(':')) {
                return false;
            }
            if (!handler(key)) {
                if (!SkipValue()) {
                    return false;
                }
            }
            if (Take('}')) {
                return true;
            }
            if (!Take(',')) {
                return false;
            }
        }
    }
};

inline std::string TrimSpaces(std::string value) {
    const size_t begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(begin, end - begin + 1);
}

}  // namespace detail

// manifest.json 解析（伺服器產生）：頂層 readingDirection/pageCount
// 加 metadata{title,author,series,number,volume} 與
// chapters[{title,page,depth}]（page 1-based）。舊 manifest（無
// metadata/chapters）行為不變；未知欄位跳過；chapters 上限 512
// 條、章名上限 192 bytes、metadata 欄位上限 256 bytes、depth
// clamp 0..6、page clamp 1..1000000（與實際頁數的 clamp 在
// 開書時做）。空章名條目跳過。
inline Manifest ParseManifest(const std::string& json) {
    Manifest m;
    m.present = true;
    detail::JsonScanner scan(json);
    auto parse_metadata = [&]() -> bool {
        return scan.ParseObject([&](const std::string& key) -> bool {
            std::string* field = nullptr;
            if (key == "title") {
                field = &m.metadata.title;
            } else if (key == "author") {
                field = &m.metadata.author;
            } else if (key == "series") {
                field = &m.metadata.series;
            } else if (key == "number") {
                field = &m.metadata.number;
            }
            if (field) {
                if (scan.Peek() == '"') {
                    std::string value;
                    if (!scan.ParseString(value, 256)) {
                        return true;  // 已消費（失敗即停外層）
                    }
                    *field = detail::TrimSpaces(std::move(value));
                    return true;
                }
                long number = 0;
                if (scan.ParseInt(&number)) {
                    *field = std::to_string(number);
                    return true;
                }
                return false;
            }
            if (key == "volume") {
                long volume = 0;
                if (scan.ParseInt(&volume)) {
                    m.metadata.volume = static_cast<int>(volume);
                    m.metadata.has_volume = true;
                    return true;
                }
                std::string value;
                if (scan.Peek() == '"' && scan.ParseString(value, 32)) {
                    long parsed = 0;
                    detail::JsonScanner inner(value);
                    if (inner.ParseInt(&parsed)) {
                        m.metadata.volume = static_cast<int>(parsed);
                        m.metadata.has_volume = true;
                    }
                    return true;
                }
                return false;
            }
            return false;
        });
    };
    auto parse_chapters = [&]() -> bool {
        if (!scan.Take('[')) {
            return false;
        }
        // 交易性：陣列語法損壞時整段丟棄（退回逐頁目錄），
        // 不留半套章節目錄。
        std::vector<Chapter> parsed;
        if (scan.Take(']')) {
            m.chapters = std::move(parsed);
            return true;
        }
        for (;;) {
            Chapter chapter;
            bool has_title = false;
            const bool ok = scan.ParseObject([&](const std::string& key) -> bool {
                if (key == "title" && scan.Peek() == '"') {
                    std::string value;
                    if (scan.ParseString(value, 192)) {
                        chapter.title = detail::TrimSpaces(std::move(value));
                        has_title = !chapter.title.empty();
                    }
                    return true;
                }
                if (key == "page" || key == "depth") {
                    long value = 0;
                    if (scan.ParseInt(&value)) {
                        if (key == "page") {
                            chapter.page = static_cast<int>(
                                std::clamp<long>(value, 1, 1000000));
                        } else {
                            chapter.depth =
                                static_cast<int>(std::clamp<long>(value, 0, 6));
                        }
                        return true;
                    }
                    return false;
                }
                return false;
            });
            if (!ok) {
                return false;
            }
            if (has_title && parsed.size() < 512) {
                parsed.push_back(std::move(chapter));
            }
            if (scan.Take(']')) {
                m.chapters = std::move(parsed);
                return true;
            }
            if (!scan.Take(',')) {
                return false;
            }
        }
    };
    scan.ParseObject([&](const std::string& key) -> bool {
        if (key == "readingDirection" && scan.Peek() == '"') {
            std::string value;
            if (!scan.ParseString(value, 32)) {
                return true;
            }
            const std::string dir = LowerAscii(value);
            if (dir == "rtl" || dir == "right-to-left" || dir == "right_to_left") {
                m.right_to_left = true;
                m.has_direction = true;
            } else if (dir == "ltr" || dir == "left-to-right" || dir == "left_to_right") {
                m.right_to_left = false;
                m.has_direction = true;
            }
            return true;
        }
        if (key == "pageCount") {
            long value = 0;
            if (scan.ParseInt(&value)) {
                m.page_count = static_cast<int>(std::clamp<long>(value, 0, 1000000));
                return true;
            }
            return false;
        }
        if (key == "metadata" && scan.Peek() == '{') {
            parse_metadata();
            return true;
        }
        if (key == "chapters" && scan.Peek() == '[') {
            parse_chapters();
            return true;
        }
        return false;
    });
    return m;
}

// 目前頁（1-based）所屬章節索引：起始頁 <= 目前頁中最大者，
// 同頁多章取後者（較具體）；皆未開始回 -1。starts 為各章起始頁。
inline int TocIndexForPage(const std::vector<int>& starts, int page) {
    int best = -1;
    int best_start = 0;
    for (size_t i = 0; i < starts.size(); ++i) {
        if (starts[i] <= page && starts[i] >= best_start) {
            best = static_cast<int>(i);
            best_start = starts[i];
        }
    }
    return best;
}

// 書架顯示名組字：series 優先（加卷/集），無 series 用 title；
// series 與 title 並存且 title 非重複時附上。volume_fmt 形如
// "%s 第%d卷"、number_fmt 形如 "%s #%s"，由呼叫端給在地化字串。
inline std::string ComposeMetadataTitle(const Metadata& metadata, const char* volume_fmt,
                                        const char* number_fmt) {
    const std::string& base = !metadata.series.empty() ? metadata.series : metadata.title;
    if (base.empty()) {
        return {};
    }
    std::string out = base;
    if (!metadata.series.empty()) {
        char buffer[512];
        if (metadata.has_volume && metadata.volume > 0 && volume_fmt) {
            std::snprintf(buffer, sizeof(buffer), volume_fmt, base.c_str(), metadata.volume);
            out = buffer;
        } else if (!metadata.number.empty() && number_fmt) {
            std::snprintf(buffer, sizeof(buffer), number_fmt, base.c_str(),
                          metadata.number.c_str());
            out = buffer;
        }
        if (!metadata.title.empty() && metadata.title != metadata.series &&
            metadata.title.find(metadata.series) == std::string::npos) {
            out += " " + metadata.title;
        }
    }
    return out;
}

}  // namespace cbz_pages
