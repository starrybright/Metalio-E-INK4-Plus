#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>
#include <new>
#include <unordered_map>
#include <esp_log.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "epub_document.h"
#include "book_library.h"
#include "infra/diagnostics/firmware_memory.h"
#include "html_content.h"
#include "zip_image_decode.h"

static constexpr const char* TAG = "EpubDoc";

struct EpubStreamGuard {
    ZipReader& zip;
    ~EpubStreamGuard() {
        zip.CloseEntryStream();
    }
};

static size_t EpubAvailableMemory() {
    const size_t free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return free > kFirmwarePsramReserveBytes ? free - kFirmwarePsramReserveBytes : 0;
}

static std::string BytesToString(const std::vector<uint8_t>& bytes) {
    return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

static std::string XmlAttr(const std::string& tag, const char* attr) {
    const size_t alen = std::strlen(attr);
    for (size_t i = 0; i + alen < tag.size(); ++i) {
        bool match = true;
        for (size_t k = 0; k < alen; ++k) {
            const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(tag[i + k])));
            const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(attr[k])));
            if (a != b) {
                match = false;
                break;
            }
        }
        if (!match) {
            continue;
        }
        if (i > 0) {
            const char prev = tag[i - 1];
            if (std::isalnum(static_cast<unsigned char>(prev)) || prev == '_' || prev == '-' || prev == ':') {
                continue;
            }
        }
        size_t j = i + alen;
        while (j < tag.size() && std::isspace(static_cast<unsigned char>(tag[j]))) {
            ++j;
        }
        if (j >= tag.size() || tag[j] != '=') {
            continue;
        }
        ++j;
        while (j < tag.size() && std::isspace(static_cast<unsigned char>(tag[j]))) {
            ++j;
        }
        if (j >= tag.size()) {
            return {};
        }
        char quote = 0;
        if (tag[j] == '"' || tag[j] == '\'') {
            quote = tag[j++];
        }
        std::string val;
        while (j < tag.size()) {
            if (quote) {
                if (tag[j] == quote) {
                    break;
                }
            } else if (tag[j] == ' ' || tag[j] == '\t' || tag[j] == '>' || tag[j] == '/') {
                break;
            }
            val.push_back(tag[j++]);
        }
        return DecodeHtmlEntities(val);
    }
    return {};
}

static std::string LocalName(const std::string& tag_name) {
    const size_t colon = tag_name.find(':');
    return colon == std::string::npos ? tag_name : tag_name.substr(colon + 1);
}

static bool TagNameIs(const std::string& open_tag, const char* local) {
    std::string name;
    size_t i = 0;
    if (!open_tag.empty() && open_tag[0] == '<') {
        i = 1;
    }
    while (i < open_tag.size() && (std::isalnum(static_cast<unsigned char>(open_tag[i])) || open_tag[i] == ':' ||
                                   open_tag[i] == '_' || open_tag[i] == '-')) {
        name.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(open_tag[i]))));
        ++i;
    }
    return LocalName(name) == local;
}

static std::string TextBetween(const std::string& xml, size_t open_end, const char* close_local) {
    const std::string close1 = std::string("</") + close_local + ">";
    const std::string close2 = std::string("</dc:") + close_local + ">";
    size_t close = xml.find(close1, open_end);
    if (close == std::string::npos) {
        close = xml.find(close2, open_end);
    }
    if (close == std::string::npos) {
        const std::string needle = "</";
        size_t p = open_end;
        while ((p = xml.find(needle, p)) != std::string::npos) {
            size_t e = xml.find('>', p);
            if (e == std::string::npos) {
                break;
            }
            std::string t = xml.substr(p + 2, e - (p + 2));
            while (!t.empty() && t.back() == ' ') {
                t.pop_back();
            }
            const size_t colon = t.find(':');
            const std::string local = colon == std::string::npos ? t : t.substr(colon + 1);
            if (local == close_local) {
                close = p;
                break;
            }
            p = e + 1;
        }
    }
    if (close == std::string::npos || close < open_end) {
        return {};
    }
    return DecodeHtmlEntities(xml.substr(open_end, close - open_end));
}

static void TrimInPlace(std::string& s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\n' || s.front() == '\r' || s.front() == '\t')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\n' || s.back() == '\r' || s.back() == '\t')) {
        s.pop_back();
    }
}

std::string EpubDocument::DirOf(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) {
        return {};
    }
    return path.substr(0, slash + 1);
}

void EpubDocument::Close() {
    zip_.Close();
    ClearMetadata();
    spine_.clear();
}

bool EpubDocument::Open(const char* path, bool load_toc) {
    error_ = BookReadError::kInvalidData;
    Close();
    if (path == nullptr) {
        return false;
    }
    if (!zip_.Open(path)) {
        error_ = zip_.Error();
        return false;
    }
    path_ = path;
    if (!ParseContainer(load_toc)) {
        if (error_ == BookReadError::kInvalidData && zip_.Error() != BookReadError::kNone) {
            error_ = zip_.Error();
        }
        Close();
        return false;
    }
    return true;
}

bool EpubDocument::ParseContainer(bool load_toc) {
    std::vector<uint8_t> bytes;
    if (!zip_.ReadEntry("META-INF/container.xml", bytes, 64 * 1024)) {
        ESP_LOGE(TAG, "missing container.xml");
        return false;
    }
    const std::string xml = BytesToString(bytes);
    size_t pos = 0;
    std::string opf;
    while ((pos = xml.find("rootfile", pos)) != std::string::npos) {
        const size_t tag_end = xml.find('>', pos);
        if (tag_end == std::string::npos) {
            break;
        }
        const std::string tag = xml.substr(pos, tag_end - pos);
        const std::string media = XmlAttr(tag, "media-type");
        const std::string full = XmlAttr(tag, "full-path");
        if (!full.empty() && (media.empty() || media.find("oebps-package") != std::string::npos ||
                              media.find("opf") != std::string::npos)) {
            opf = full;
            break;
        }
        pos = tag_end + 1;
    }
    if (opf.empty()) {
        ESP_LOGE(TAG, "rootfile not found");
        return false;
    }
    return ParseOpf(NormalizeZipPath({}, opf), load_toc);
}

bool EpubDocument::ParseOpf(const std::string& opf_path, bool load_toc) try {
    size_t opf_size = 0;
    if (!zip_.GetUncompressedSize(opf_path.c_str(), &opf_size)) {
        error_ = zip_.Error();
        ESP_LOGE(TAG, "opf size lookup failed error=%d", static_cast<int>(error_));
        return false;
    }
    FirmwareMemoryDemand demand(opf_size);
    const size_t available = EpubAvailableMemory();
    if (opf_size >= available) {
        error_ = BookReadError::kNoMemory;
        ESP_LOGE(TAG, "opf read rejected bytes=%zu available=%zu", opf_size, available);
        return false;
    }
    std::string xml;
    if (!zip_.OpenEntryStream(opf_path.c_str())) {
        error_ = zip_.Error();
        ESP_LOGE(TAG, "opf open failed error=%d", static_cast<int>(error_));
        return false;
    }
    {
        EpubStreamGuard guard{zip_};
        // 直接填充字符串，避免大型 OPF 同时保留字节缓冲和完整 XML 副本。
        if (opf_size >= EpubAvailableMemory()) {
            error_ = BookReadError::kNoMemory;
            ESP_LOGE(TAG, "opf read stopped reason=memory_budget");
            return false;
        }
        xml.reserve(opf_size);
        char buffer[1024];
        size_t count;
        while ((count = zip_.EntryStreamRead(reinterpret_cast<uint8_t*>(buffer), sizeof(buffer))) != 0) {
            xml.append(buffer, count);
        }
        if (zip_.EntryStreamError()) {
            error_ = zip_.Error();
            ESP_LOGE(TAG, "opf read failed error=%d", static_cast<int>(error_));
            return false;
        }
    }
    const auto content_base = DirOf(opf_path);
    std::unordered_map<std::string, std::string> manifest;

    // 一次扫描：兼容 <item>/<opf:item>、<itemref>/<opf:itemref>、<meta>/<opf:meta>
    // （so-novel / EPUB4J 等会给 OPF 元素加 opf: 前缀；旧逻辑只找字面量 <item 会得到 spine=0）
    std::string cover_id, nav_href, ncx_href, toc_id;
    size_t pos = 0;
    while ((pos = xml.find('<', pos)) != std::string::npos) {
        const size_t tag_end = xml.find('>', pos);
        if (tag_end == std::string::npos) {
            break;
        }
        const std::string tag = xml.substr(pos, tag_end - pos);
        const size_t last = tag.find_last_not_of(" \t\r\n");
        const bool self_closing = last != std::string::npos && tag[last] == '/';
        if (TagNameIs(tag, "item")) {
            const std::string id = XmlAttr(tag, "id");
            const std::string href = XmlAttr(tag, "href");
            const std::string props = XmlAttr(tag, "properties");
            std::string path = NormalizeZipPath(content_base, href);
            if (XmlAttr(tag, "media-type") == "application/x-dtbncx+xml") {
                ncx_href = path;
            }
            std::string tokens = props;
            for (char& c : tokens) {
                if (std::isspace(static_cast<unsigned char>(c))) {
                    c = ' ';
                }
            }
            if ((" " + tokens + " ").find(" nav ") != std::string::npos) {
                nav_href = path;
            }
            if (!id.empty() && !href.empty()) {
                if (props.find("cover-image") != std::string::npos) {
                    cover_href_ = path;
                }
                manifest[id] = std::move(path);
            }
        } else if (TagNameIs(tag, "spine")) {
            toc_id = XmlAttr(tag, "toc");
        } else if (TagNameIs(tag, "itemref")) {
            const std::string idref = XmlAttr(tag, "idref");
            auto it = manifest.find(idref);
            if (it != manifest.end()) {
                spine_.push_back(it->second);
            }
        } else if (TagNameIs(tag, "meta")) {
            const std::string name = XmlAttr(tag, "name");
            const std::string content = XmlAttr(tag, "content");
            if (name == "cover" && !content.empty()) {
                cover_id = content;
            }
        } else if (TagNameIs(tag, "title") && title_.empty() && !self_closing) {
            title_ = TextBetween(xml, tag_end + 1, "title");
            TrimInPlace(title_);
        } else if (TagNameIs(tag, "language") && language_.empty() && !self_closing) {
            language_ = TextBetween(xml, tag_end + 1, "language");
            TrimInPlace(language_);
        } else if ((TagNameIs(tag, "creator") || TagNameIs(tag, "author")) && author_.empty() && !self_closing) {
            author_ = TextBetween(xml, tag_end + 1, TagNameIs(tag, "creator") ? "creator" : "author");
            TrimInPlace(author_);
        }
        pos = tag_end + 1;
    }

    if (cover_href_.empty() && !cover_id.empty()) {
        auto it = manifest.find(cover_id);
        if (it != manifest.end()) {
            cover_href_ = it->second;
        }
    }

    if (title_.empty()) {
        title_ = TitleFromPath(path_.c_str());
    }

    const auto ncx = manifest.find(toc_id);
    if (ncx != manifest.end()) {
        ncx_href = ncx->second;
    }
    manifest.clear();
    std::string().swap(xml);
    if (load_toc) {
        if (nav_href.empty() || !ParseNavigation(nav_href, false)) {
            if (!ncx_href.empty()) {
                ParseNavigation(ncx_href, true);
            }
        }
    }
    ESP_LOGI(TAG, "opf ok spine=%d toc=%u", SpineCount(), static_cast<unsigned>(toc_.size()));
    return !spine_.empty();
} catch (const std::bad_alloc&) {
    error_ = BookReadError::kNoMemory;
    ESP_LOGE(TAG, "opf allocation failed stage=read_or_parse");
    return false;
}

bool EpubDocument::ParseNavigation(const std::string& href, bool ncx) try {
    struct Node {
        std::string title;   // 目录标签文本
        std::string link;    // 相对导航文档的链接
        uint16_t depth = 0;  // 原生嵌套层级
    };

    if (!zip_.OpenEntryStream(href.c_str())) {
        ESP_LOGW(TAG, "toc open failed format=%s error=%d", ncx ? "ncx" : "nav", static_cast<int>(zip_.Error()));
        return false;
    }
    EpubStreamGuard guard{zip_};
    std::vector<Node> nodes;
    std::vector<size_t> stack;
    std::string tag, type_attribute = "epub:type";
    bool in_tag = false, invalid = false;
    char quote = 0;
    int nav_depth = 0, list_depth = 0, span_depth = 0;
    size_t capture = SIZE_MAX, total = 0;
    const auto add = [&](const std::string& link, int depth) -> size_t {
        if (depth < 0 || depth > 64) {
            invalid = true;
            return SIZE_MAX;
        }
        const size_t growth = nodes.size() == nodes.capacity() ? (nodes.size() + 1) * 2 * sizeof(Node) : 0;
        if (growth + link.size() + 1024 > EpubAvailableMemory()) {
            invalid = true;
            ESP_LOGW(TAG, "toc parse stopped reason=memory_budget");
            return SIZE_MAX;
        }
        nodes.push_back({{}, link, static_cast<uint16_t>(std::max(0, depth))});
        return nodes.size() - 1;
    };
    uint8_t bytes[1024];
    size_t count = 0;
    while (!invalid && (count = zip_.EntryStreamRead(bytes, sizeof(bytes))) != 0) {
        total += count;

        for (size_t i = 0; i < count && !invalid; ++i) {
            const char c = static_cast<char>(bytes[i]);
            if (!in_tag) {
                if (c == '<') {
                    tag = "<";
                    in_tag = true;
                    quote = 0;
                } else if (capture != SIZE_MAX) {
                    if (nodes[capture].title.size() >= 1024) {
                        invalid = true;
                        break;
                    }
                    nodes[capture].title.push_back(c);
                }
                continue;
            }
            tag.push_back(c);
            if (tag.size() > 4096) {
                invalid = true;
                break;
            }
            if (tag.compare(0, 4, "<!--") == 0) {
                if (tag.size() >= 7 && tag.compare(tag.size() - 3, 3, "-->") == 0) {
                    in_tag = false;
                }
                continue;
            }
            if (tag.compare(0, 9, "<![CDATA[") == 0) {
                if (tag.size() >= 12 && tag.compare(tag.size() - 3, 3, "]]>") == 0) {
                    if (capture != SIZE_MAX) {
                        for (char literal : tag.substr(9, tag.size() - 12)) {
                            if (literal == '&') {
                                nodes[capture].title += "&amp;";
                            } else {
                                nodes[capture].title += literal;
                            }
                        }
                        if (nodes[capture].title.size() > 1024) {
                            invalid = true;
                        }
                    }
                    in_tag = false;
                }
                continue;
            }
            if (quote) {
                if (c == quote) {
                    quote = 0;
                }
                continue;
            }
            if (c == '\'' || c == '"') {
                quote = c;
                continue;
            }
            if (c != '>') {
                continue;
            }
            in_tag = false;
            const bool closing = tag.size() > 1 && tag[1] == '/';
            const std::string open = closing ? "<" + tag.substr(2) : tag;
            size_t ns = 0;
            while ((ns = tag.find("xmlns:", ns)) != std::string::npos) {
                size_t end = ns + 6;
                while (end < tag.size() &&
                       (std::isalnum(static_cast<unsigned char>(tag[end])) || tag[end] == '_' || tag[end] == '-')) {
                    ++end;
                }
                const std::string key = tag.substr(ns, end - ns);
                if (XmlAttr(tag, key.c_str()) == "http://www.idpf.org/2007/ops") {
                    type_attribute = key.substr(6) + ":type";
                }
                ns = end;
            }
            if (ncx) {
                if (TagNameIs(open, "navpoint")) {
                    capture = SIZE_MAX;
                    if (closing) {
                        if (stack.empty()) {
                            invalid = true;
                        } else {
                            stack.pop_back();
                        }
                    } else {
                        const size_t index = add({}, stack.size());
                        if (index != SIZE_MAX) {
                            stack.push_back(index);
                        }
                    }
                } else if (TagNameIs(open, "text") && !stack.empty()) {
                    capture = closing ? SIZE_MAX : stack.back();
                } else if (!closing && TagNameIs(open, "content") && !stack.empty()) {
                    nodes[stack.back()].link = XmlAttr(tag, "src");
                }
            } else if (TagNameIs(open, "nav")) {
                if (closing) {
                    if (nav_depth > 0) {
                        --nav_depth;
                    }
                    capture = SIZE_MAX;
                } else {
                    std::string type = XmlAttr(tag, type_attribute.c_str());
                    for (char& t : type) {
                        if (std::isspace(static_cast<unsigned char>(t))) {
                            t = ' ';
                        }
                    }
                    if (nav_depth > 0 || (" " + type + " ").find(" toc ") != std::string::npos ||
                        XmlAttr(tag, "role") == "doc-toc") {
                        ++nav_depth;
                    }
                }
            } else if (nav_depth > 0) {
                if (TagNameIs(open, "ol")) {
                    list_depth += closing ? -1 : 1;
                } else if (TagNameIs(open, "a")) {
                    if (closing) {
                        capture = SIZE_MAX;
                        span_depth = 0;
                    } else {
                        capture = add(XmlAttr(tag, "href"), list_depth - 1);
                        span_depth = 0;
                    }
                } else if (TagNameIs(open, "span")) {
                    if (!closing && capture == SIZE_MAX) {
                        capture = add({}, list_depth - 1);
                        span_depth = 1;
                    } else if (!closing && span_depth > 0) {
                        ++span_depth;
                    } else if (closing && span_depth > 0 && --span_depth == 0) {
                        capture = SIZE_MAX;
                    }
                }
            }
        }
        vTaskDelay(1);
    }
    const bool failed = invalid || in_tag || quote || zip_.EntryStreamError() || !stack.empty() || nav_depth != 0;

    if (failed) {
        ESP_LOGW(TAG, "toc parse failed format=%s bytes=%u reason=markup_or_read", ncx ? "ncx" : "nav", static_cast<unsigned>(total));
        return false;
    }
    std::vector<ChapterTocEntry> parsed;
    for (size_t i = 0; i < nodes.size(); ++i) {
        Node& node = nodes[i];
        if (node.link.empty()) {
            for (size_t j = i + 1; j < nodes.size() && nodes[j].depth > node.depth; ++j) {
                if (!nodes[j].link.empty()) {
                    node.link = nodes[j].link;
                    break;
                }
            }
        }
        std::string title;
        for (char c : DecodeHtmlEntities(node.title)) {
            if (std::isspace(static_cast<unsigned char>(c))) {
                if (!title.empty() && title.back() != ' ') {
                    title += ' ';
                }
            } else {
                title += c;
            }
        }
        TrimInPlace(title);
        if (title.empty() || node.link.empty() || node.link.find(':') != std::string::npos) {
            continue;
        }
        const size_t hash = node.link.find('#');
        const std::string path = hash == 0 ? href : NormalizeZipPath(DirOf(href), node.link);
        const auto item = std::find(spine_.begin(), spine_.end(), path);
        if (item == spine_.end()) {
            continue;
        }
        ChapterTocEntry entry;
        entry.title = std::move(title);
        entry.depth = node.depth;
        entry.spine_index = item - spine_.begin();
        if (hash != std::string::npos) {
            entry.fragment = DecodeUrlComponent(node.link.substr(hash + 1));
            if (entry.fragment.size() > 1024 || (hash + 1 < node.link.size() && entry.fragment.empty())) {
                continue;
            }
        }
        parsed.push_back(std::move(entry));
    }
    if (parsed.empty()) {
        ESP_LOGW(TAG, "toc has no local targets format=%s", ncx ? "ncx" : "nav");
        return false;
    }
    toc_.swap(parsed);
    return true;
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "toc parse failed format=%s reason=no_memory", ncx ? "ncx" : "nav");
    return false;
}

bool EpubDocument::DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                                       const std::atomic<bool>* abort, ImageDecodeError* error) {
    out.Reset();
    if (href == nullptr || href[0] == '\0') {
        if (error) {
            *error = ImageDecodeError::kInvalidArgument;
        }
        return false;
    }
    return DecodeZipEntryImageToL8(zip_, href, max_w, max_h, out, abort, error);
}

bool EpubDocument::LoadItemBytes(const char* href, std::vector<uint8_t>& out, size_t max_bytes) {
    out.clear();
    if (href == nullptr || href[0] == '\0') {
        return false;
    }
    return zip_.ReadEntry(href, out, max_bytes);
}

bool EpubDocument::GetItemUncompressedSize(const char* href, size_t* size) {
    if (href == nullptr || href[0] == '\0' || size == nullptr) {
        return false;
    }
    return zip_.GetUncompressedSize(href, size);
}

bool EpubDocument::ReadChapter(int index, HtmlBlockParser& parser, const std::atomic<bool>* cancelled) {
    const auto& href = spine_[index];
    if (!zip_.OpenEntryStream(href.c_str())) {
        error_ = zip_.Error();
        return false;
    }

    EpubStreamGuard guard{zip_};
    parser.base_dir = DirOf(href);
    uint8_t bytes[2048];
    size_t since_yield = 0;
    while (!zip_.EntryStreamEof()) {
        if (!ContinueReading(cancelled, since_yield, 16 * 1024)) {
            return false;
        }
        const size_t got = zip_.EntryStreamRead(bytes, sizeof(bytes));
        if (zip_.EntryStreamError() || (!got && !zip_.EntryStreamEof())) {
            error_ = zip_.Error();
            return false;
        }
        since_yield += got;
        if (!parser.Feed(bytes, got)) {
            return false;
        }
    }
    return true;
}

bool EpubDocument::DetectPageImages() {
    if (spine_.empty()) {
        return false;
    }
    size_t markup_bytes = 0;
    for (int index = 0; index < SpineCount(); ++index) {
        size_t size = 0;
        // 一页一图的标记文档应很小；大型或复杂文档保留普通图文排版。
        if (!zip_.GetUncompressedSize(spine_[index].c_str(), &size) || size > 128 * 1024 ||
            size > 4 * 1024 * 1024 - markup_bytes) {
            return false;
        }
        markup_bytes += size;
        if (!IsSingleImagePage(index)) {
            return false;
        }
    }
    return true;
}
