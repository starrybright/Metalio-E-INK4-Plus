#pragma once

// Content-Range parsing for resumable downloads. Pure logic, host-testable
// (tools/tests/test_http_range.cc).

#include <cctype>
#include <cstdint>
#include <string>

namespace http_range {

struct ContentRange {
    bool valid = false;
    bool unsatisfiable = false;  // "bytes */N"
    uint64_t start = 0;
    uint64_t end = 0;
    uint64_t total = 0;  // 0 when "*" or absent
};

inline bool ParseUint(const std::string& s, size_t& i, uint64_t& out) {
    bool any = false;
    uint64_t value = 0;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        value = value * 10 + static_cast<uint64_t>(s[i] - '0');
        ++i;
        any = true;
    }
    out = value;
    return any;
}

inline ContentRange ParseContentRange(const std::string& header) {
    ContentRange r;
    size_t i = 0;
    auto skip_space = [&]() {
        while (i < header.size() && header[i] == ' ') ++i;
    };
    skip_space();
    const std::string unit = "bytes";
    if (header.compare(i, unit.size(), unit) != 0) {
        return r;
    }
    i += unit.size();
    skip_space();
    if (i < header.size() && header[i] == '*') {
        r.unsatisfiable = true;
        ++i;
    } else {
        if (!ParseUint(header, i, r.start)) return r;
        if (i >= header.size() || header[i] != '-') return r;
        ++i;
        if (!ParseUint(header, i, r.end) || r.end < r.start) return r;
    }
    skip_space();
    if (i >= header.size() || header[i] != '/') return r;
    ++i;
    skip_space();
    if (i < header.size() && header[i] == '*') {
        ++i;
    } else if (!ParseUint(header, i, r.total)) {
        return r;
    }
    r.valid = true;
    return r;
}

}  // namespace http_range
