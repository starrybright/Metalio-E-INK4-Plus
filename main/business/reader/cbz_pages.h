#pragma once

// CBZ page filtering / natural sort / manifest parsing.
// Pure logic, no ESP-IDF dependency, host-testable (tools/tests/test_cbz_pages.cc).

#include <algorithm>
#include <cctype>
#include <cstdint>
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

struct Manifest {
    bool present = false;
    bool right_to_left = false;
    bool has_direction = false;
    int page_count = 0;
};

// Minimal tolerant scan of manifest.json (server-generated, flat fields).
// Accepts "readingDirection":"rtl"|"ltr" (also right-to-left/left-to-right)
// and "pageCount":N. Unknown fields ignored.
inline Manifest ParseManifest(const std::string& json) {
    Manifest m;
    m.present = true;
    const std::string lower = LowerAscii(json);
    auto string_field = [&](const char* key) -> std::string {
        const size_t k = lower.find(key);
        if (k == std::string::npos) return {};
        const size_t colon = lower.find(':', k + std::string(key).size());
        if (colon == std::string::npos) return {};
        const size_t open = lower.find('"', colon);
        if (open == std::string::npos) return {};
        const size_t close = lower.find('"', open + 1);
        if (close == std::string::npos) return {};
        return lower.substr(open + 1, close - open - 1);
    };
    const std::string dir = string_field("readingdirection");
    if (dir == "rtl" || dir == "right-to-left" || dir == "right_to_left") {
        m.right_to_left = true;
        m.has_direction = true;
    } else if (dir == "ltr" || dir == "left-to-right" || dir == "left_to_right") {
        m.right_to_left = false;
        m.has_direction = true;
    }
    const size_t k = lower.find("pagecount");
    if (k != std::string::npos) {
        const size_t colon = lower.find(':', k);
        if (colon != std::string::npos) {
            long value = 0;
            bool any = false;
            for (size_t i = colon + 1; i < lower.size(); ++i) {
                if (std::isdigit(static_cast<unsigned char>(lower[i]))) {
                    value = value * 10 + (lower[i] - '0');
                    any = true;
                    if (value > 1000000) break;
                } else if (any) {
                    break;
                }
            }
            if (any) m.page_count = static_cast<int>(value);
        }
    }
    return m;
}

}  // namespace cbz_pages
