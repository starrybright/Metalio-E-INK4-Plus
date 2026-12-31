#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <sys/stat.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "fb2_document.h"
#include "text_encoding.h"
#include "infra/image/image_geometry.h"
#include "infra/image/image_stream.h"
#include "infra/diagnostics/firmware_memory.h"

static constexpr const char* kFb2Tag = "Fb2Doc";
static constexpr size_t kFb2TextBytes = 2048; // 输出片段上限，不拆 UTF-8 字符或实体
static constexpr size_t kFb2MaxEntries = 16384; // 有界章节及图片索引
static constexpr size_t kFb2MaxDepth = 128; // XML 嵌套上限

static bool Fb2Cancelled(const std::atomic<bool>* cancelled) {
    return cancelled && cancelled->load(std::memory_order_relaxed);
}

static std::string Fb2LocalName(const std::string& name) {
    const size_t colon = name.find(':');
    return colon == std::string::npos ? name : name.substr(colon + 1);
}

static std::string Fb2Attribute(const std::string& tag, const char* name) {
    constexpr char space[] = " \t\r\n";
    size_t pos = tag.find_first_of(space);
    while (pos != std::string::npos) {
        const size_t begin = tag.find_first_not_of(space, pos);
        const size_t end_key = tag.find_first_of("= \t\r\n", begin);
        if (end_key == std::string::npos) {
            break;
        }
        const size_t equal = tag.find_first_not_of(space, end_key);
        if (equal == std::string::npos || tag[equal] != '=') {
            break;
        }
        pos = tag.find_first_not_of(space, equal + 1);
        if (pos == std::string::npos || (tag[pos] != '\'' && tag[pos] != '"')) {
            break;
        }
        const char quote = tag[pos++];
        const size_t end = tag.find(quote, pos);
        if (end == std::string::npos) {
            break;
        }
        if (Fb2LocalName(tag.substr(begin, end_key - begin)) == name) {
            return DecodeHtmlEntities(tag.substr(pos, end - pos));
        }
        pos = end + 1;
    }
    return {};
}

static void Fb2Trim(std::string& text) {
    const size_t begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        text.clear();
        return;
    }
    text = text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

static void Fb2AppendBounded(std::string& text, const std::string& value) {
    if (text.size() >= kFb2TextBytes) {
        return;
    }
    size_t count = std::min(value.size(), kFb2TextBytes - text.size());
    while (count > 0 && count < value.size() && (static_cast<uint8_t>(value[count]) & 0xc0) == 0x80) {
        --count;
    }
    text.append(value, 0, count);
}

static bool Fb2DetectEncoding(FILE* file, int& encoding, uint32_t& begin) {
    char bytes[512];
    const size_t count = std::fread(bytes, 1, sizeof(bytes), file);
    if (std::ferror(file)) {
        return false;
    }
    const auto* raw = reinterpret_cast<const uint8_t*>(bytes);
    begin = 0;
    if (count >= 2 && raw[0] == 0xff && raw[1] == 0xfe) {
        encoding = 1;
        begin = 2;
    } else if (count >= 2 && raw[0] == 0xfe && raw[1] == 0xff) {
        encoding = 2;
        begin = 2;
    } else if (count >= 4 && raw[0] == '<' && raw[1] == 0 && raw[2] == '?' && raw[3] == 0) {
        encoding = 1;
    } else if (count >= 4 && raw[0] == 0 && raw[1] == '<' && raw[2] == 0 && raw[3] == '?') {
        encoding = 2;
    } else {
        encoding = 0;
        if (count >= 3 && raw[0] == 0xef && raw[1] == 0xbb && raw[2] == 0xbf) {
            begin = 3;
        }
        std::string declaration(bytes + begin, count - begin);
        declaration.resize(std::min(declaration.size(), declaration.find("?>")));
        std::transform(declaration.begin(), declaration.end(), declaration.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (declaration.compare(0, 5, "<?xml") == 0) {
            const std::string declared = Fb2Attribute(declaration, "encoding");
            if (declared == "windows-1251" || declared == "cp1251") {
                encoding = begin == 0 ? 3 : -1;
            } else if (!declared.empty() && declared != "utf-8" && declared != "utf8") {
                encoding = -1;
            }
        }
    }
    return true;
}

// 文件偏移始终采用原始编码字节，重排及编码转换不会改变章节索引。
class Fb2Input {
public:
    std::unique_ptr<FILE, decltype(&std::fclose)> file{nullptr, std::fclose};
    BookReadError error = BookReadError::kNone;
    uint32_t offset = 0, limit = UINT32_MAX;
    int encoding = 0;
    const std::atomic<bool>* cancelled = nullptr;
    const std::function<bool()>* interrupted = nullptr;

    bool Open(const char* path, uint32_t begin, uint32_t end, int code) {
        file.reset(std::fopen(path, "rb"));
        if (!file || (code < 0 && !Fb2DetectEncoding(file.get(), code, begin))) {
            error = BookReadError::kFileIo;
            return false;
        }
        limit = end;
        encoding = code;
        return Seek(begin);
    }

    bool Seek(uint32_t begin) {
        if (std::fseek(file.get(), begin, SEEK_SET) != 0) {
            error = BookReadError::kFileIo;
            return false;
        }
        offset = begin;
        cursor_ = size_ = 0;
        return true;
    }

    int Byte() {
        if (Fb2Cancelled(cancelled)) {
            error = BookReadError::kCancelled;
            return -1;
        }
        if (offset >= limit) {
            return -1;
        }
        if (cursor_ == size_) {
            if (interrupted && *interrupted && (*interrupted)()) {
                error = BookReadError::kCancelled;
                return -1;
            }
            if ((offset & 0x7fff) < buffer_.size()) {
                vTaskDelay(1);
            }
            size_ = std::fread(buffer_.data(), 1, std::min<size_t>(buffer_.size(), limit - offset), file.get());
            cursor_ = 0;
            if (!size_) {
                error = BookReadError::kFileIo;
                return -1;
            }
        }
        ++offset;
        return buffer_[cursor_++];
    }

    int Codepoint() {
        const int first = Byte();
        if (first < 0) {
            return -1;
        }
        uint32_t cp = first;
        if (encoding == 1 || encoding == 2) {
            const int second = Byte();
            if (second < 0) {
                return Invalid();
            }
            cp = encoding == 1 ? first | (second << 8) : (first << 8) | second;
            if (cp >= 0xd800 && cp <= 0xdbff) {
                const int a = Byte(), b = Byte();
                if (a < 0 || b < 0) {
                    return Invalid();
                }
                const uint32_t tail = encoding == 1 ? a | (b << 8) : (a << 8) | b;
                if (tail < 0xdc00 || tail > 0xdfff) {
                    return Invalid();
                }
                cp = 0x10000 + ((cp - 0xd800) << 10) + tail - 0xdc00;
            } else if (cp >= 0xdc00 && cp <= 0xdfff) {
                return Invalid();
            }
        } else if (encoding == 3 && first >= 0x80) {
            static constexpr uint16_t low[] = {
                0x0402, 0x0403, 0x201a, 0x0453, 0x201e, 0x2026, 0x2020, 0x2021,
                0x20ac, 0x2030, 0x0409, 0x2039, 0x040a, 0x040c, 0x040b, 0x040f,
                0x0452, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                0, 0x2122, 0x0459, 0x203a, 0x045a, 0x045c, 0x045b, 0x045f,
                0x00a0, 0x040e, 0x045e, 0x0408, 0x00a4, 0x0490, 0x00a6, 0x00a7,
                0x0401, 0x00a9, 0x0404, 0x00ab, 0x00ac, 0x00ad, 0x00ae, 0x0407,
                0x00b0, 0x00b1, 0x0406, 0x0456, 0x0491, 0x00b5, 0x00b6, 0x00b7,
                0x0451, 0x2116, 0x0454, 0x00bb, 0x0458, 0x0405, 0x0455, 0x0457,
            };
            cp = first >= 0xc0 ? 0x0410 + first - 0xc0 : low[first - 0x80];
        } else if (encoding == 0 && first >= 0x80) {
            const int count = first >= 0xc2 && first <= 0xdf ? 1 :
                              first >= 0xe0 && first <= 0xef ? 2 : first >= 0xf0 && first <= 0xf4 ? 3 : -1;
            if (count < 0) {
                return Invalid();
            }
            cp = first & (0x7f >> (count + 1));
            for (int i = 0; i < count; ++i) {
                const int next = Byte();
                if (next < 0x80 || next > 0xbf) {
                    return Invalid();
                }
                cp = (cp << 6) | (next & 63);
            }
            if ((count == 1 && cp < 0x80) || (count == 2 && cp < 0x800) ||
                (count == 3 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
                return Invalid();
            }
        }
        if (!cp || (cp < 0x20 && cp != '\t' && cp != '\n' && cp != '\r') || cp == 0xfffe || cp == 0xffff) {
            return Invalid();
        }
        return static_cast<int>(cp);
    }

private:
    int Invalid() {
        if (error == BookReadError::kNone) {
            error = BookReadError::kInvalidData;
        }
        return -1;
    }
    std::array<uint8_t, 1024> buffer_{};
    size_t cursor_ = 0, size_ = 0;
};

struct Fb2XmlEvent {
    std::string name, value;
    uint32_t begin = 0, end = 0;
    bool tag = false, closing = false;
};

class Fb2XmlReader {
public:
    Fb2Input input;

    bool Next(Fb2XmlEvent& event) {
        event = {};
        if (!pending_close_.empty()) {
            event.name = std::move(pending_close_);
            event.tag = event.closing = true;
            event.begin = event.end = input.offset;
            return true;
        }
        for (;;) {
            event.begin = pending_lt_ ? lt_offset_ : input.offset;
            int cp = pending_lt_ ? '<' : input.Codepoint();
            pending_lt_ = false;
            if (cp < 0) {
                return false;
            }
            if (cdata_) {
                event.value = std::move(cdata_tail_);
                cdata_tail_.clear();
                do {
                    AppendUtf8(event.value, cp);
                    if (event.value.size() >= 3 && event.value.compare(event.value.size() - 3, 3, "]]>") == 0) {
                        event.value.resize(event.value.size() - 3);
                        cdata_ = false;
                        return true;
                    }
                    if (event.value.size() >= kFb2TextBytes) {
                        const size_t held = event.value.back() == ']' ?
                            (event.value[event.value.size() - 2] == ']' ? 2 : 1) : 0;
                        cdata_tail_ = event.value.substr(event.value.size() - held);
                        event.value.resize(event.value.size() - held);
                        return true;
                    }
                    cp = input.Codepoint();
                } while (cp >= 0);
                input.error = BookReadError::kInvalidData;
                return false;
            }
            if (cp != '<') {
                bool entity = false;
                size_t entity_bytes = 0;
                do {
                    if (cp == '<') {
                        pending_lt_ = true;
                        break;
                    }
                    AppendUtf8(event.value, cp);
                    if (cp == '&') {
                        entity = true;
                        entity_bytes = 0;
                    } else if (entity && cp == ';') {
                        entity = false;
                    }
                    if (entity && ++entity_bytes > 32) {
                        input.error = BookReadError::kInvalidData;
                        return false;
                    }
                    if (event.value.size() >= kFb2TextBytes && !entity) {
                        break;
                    }
                    lt_offset_ = input.offset;
                    cp = input.Codepoint();
                } while (cp >= 0);
                if (entity) {
                    input.error = BookReadError::kInvalidData;
                    return false;
                }
                if (event.value.find('&') != std::string::npos) {
                    event.value = DecodeHtmlEntities(event.value);
                }
                return true;
            }
            std::string raw;
            char quote = 0;
            while ((cp = input.Codepoint()) >= 0) {
                AppendUtf8(raw, cp);
                if (raw == "!--") {
                    if (!SkipComment()) {
                        return false;
                    }
                    break;
                }
                if (raw == "![CDATA[") {
                    cdata_ = true;
                    break;
                }
                if (raw.size() > 8192 || (raw.size() > 9 && raw.front() == '!')) {
                    input.error = BookReadError::kUnsupported;
                    return false;
                }
                if (cp == '\'' || cp == '"') {
                    if (!quote) {
                        quote = static_cast<char>(cp);
                    } else if (quote == cp) {
                        quote = 0;
                    }
                }
                if (cp != '>' || quote) {
                    continue;
                }
                if (raw.front() == '?') {
                    if (raw.size() < 2 || raw[raw.size() - 2] != '?') {
                        input.error = BookReadError::kInvalidData;
                        return false;
                    }
                    break;
                }
                if (raw.front() == '!') {
                    input.error = BookReadError::kUnsupported;
                    return false;
                }
                event.tag = true;
                event.closing = raw.front() == '/';
                const size_t begin = event.closing ? 1 : 0;
                const size_t end = raw.find_first_of(" \t\r\n/>", begin);
                event.name = raw.substr(begin, end - begin);
                event.value = std::move(raw);
                event.end = input.offset;
                if (!event.closing && event.value.size() >= 2 && event.value[event.value.size() - 2] == '/') {
                    pending_close_ = event.name;
                }
                return !event.name.empty();
            }
            if (cp < 0) {
                if (input.error == BookReadError::kNone) {
                    input.error = BookReadError::kInvalidData;
                }
                return false;
            }
        }
    }

private:
    bool SkipComment() {
        std::string tail;
        for (int cp; (cp = input.Codepoint()) >= 0;) {
            AppendUtf8(tail, cp);
            if (tail.size() > 3) {
                tail.erase(0, tail.size() - 3);
            }
            if (tail == "-->") {
                return true;
            }
        }
        input.error = BookReadError::kInvalidData;
        return false;
    }
    std::string pending_close_, cdata_tail_;
    uint32_t lt_offset_ = 0;
    bool pending_lt_ = false, cdata_ = false;
};

void Fb2Document::Close() {
    ClearMetadata();
    chapters_.clear();
    binaries_.clear();
    detached_ = false;
}

void Fb2Document::DetachSd() {
    detached_ = true;
}

bool Fb2Document::ReattachSd() {
    struct stat status{};
    if (path_.empty() || stat(path_.c_str(), &status) != 0 ||
        static_cast<uint64_t>(status.st_size) != file_size_ || status.st_mtime != mtime_) {
        error_ = BookReadError::kFileIo;
        ESP_LOGW(kFb2Tag, "operation=reattach result=source_changed_or_unavailable");
        return false;
    }
    detached_ = false;
    return true;
}

bool Fb2Document::Open(const char* path, bool load_toc, const std::function<bool()>& interrupted) try {
    Close();
    if (interrupted && interrupted()) {
        error_ = BookReadError::kCancelled;
        return false;
    }
    error_ = BookReadError::kInvalidData;
    struct stat status{};
    if (!path || stat(path, &status) != 0 || !S_ISREG(status.st_mode)) {
        error_ = BookReadError::kFileIo;
    } else if (status.st_size <= 0 || static_cast<uint64_t>(status.st_size) > INT32_MAX) {
        error_ = BookReadError::kUnsupported;
    } else if (!FirmwarePsramCanAllocate(16 * 1024)) {
        error_ = BookReadError::kNoMemory;
    } else {
        path_ = path;
        file_size_ = status.st_size;
        mtime_ = status.st_mtime;
        auto reader = std::make_unique<Fb2XmlReader>();
        if (!reader->input.Open(path, 0, static_cast<uint32_t>(file_size_), -1)) {
            error_ = reader->input.error;
        } else if (reader->input.encoding < 0) {
            error_ = BookReadError::kUnsupported;
        } else {
            encoding_ = reader->input.encoding;
            reader->input.interrupted = &interrupted;
            std::vector<std::string> stack;
            std::vector<size_t> sections;
            size_t title_info_depth = 0, author_depth = 0, body_depth = 0, title_depth = 0;
            int active_toc = -1;
            bool root = false, body_seen = false, binary = false;
            std::string author_part;
            Fb2XmlEvent event;
            while (reader->Next(event)) {
                const std::string name = Fb2LocalName(event.name);
                if (!event.tag) {
                    if (stack.empty()) {
                        if (event.value.find_first_not_of(" \t\r\n") != std::string::npos) {
                            reader->input.error = BookReadError::kInvalidData;
                            break;
                        }
                        continue;
                    }
                    const auto current = Fb2LocalName(stack.back());
                    std::string* target = nullptr;
                    if (title_info_depth && current == "book-title") {
                        target = &title_;
                    } else if (title_info_depth && current == "lang") {
                        target = &language_;
                    } else if (author_depth && (current == "first-name" || current == "middle-name" ||
                               current == "last-name" || current == "nickname")) {
                        target = &author_part;
                    } else if (title_depth && active_toc >= 0) {
                        target = &toc_[active_toc].title;
                    }
                    if (target) {
                        Fb2AppendBounded(*target, event.value);
                    }
                    continue;
                }
                if (!event.closing) {
                    if (stack.empty()) {
                        if (root || name != "FictionBook") {
                            reader->input.error = BookReadError::kInvalidData;
                            break;
                        }
                        root = true;
                    }
                    if (stack.size() >= kFb2MaxDepth) {
                        reader->input.error = BookReadError::kUnsupported;
                        break;
                    }
                    stack.push_back(event.name);
                    if (name == "title-info" && stack.size() == 3 && Fb2LocalName(stack[1]) == "description") {
                        title_info_depth = stack.size();
                    }
                    if (title_info_depth && name == "author" && stack.size() == title_info_depth + 1) {
                        author_depth = stack.size();
                    }
                    if (title_info_depth && name == "image" && stack.size() >= 2 &&
                        Fb2LocalName(stack[stack.size() - 2]) == "coverpage") {
                        cover_href_ = Fb2Attribute(event.value, "href");
                    }
                    const bool body = name == "body" && stack.size() == 2;
                    if (body || (body_depth && name == "section")) {
                        if (chapters_.size() >= kFb2MaxEntries || !FirmwarePsramCanAllocate(4096)) {
                            reader->input.error = BookReadError::kNoMemory;
                            break;
                        }
                        if (body) {
                            body_depth = stack.size();
                            body_seen = true;
                        } else {
                            chapters_.back().end = event.begin;
                            sections.push_back(chapters_.size());
                        }
                        chapters_.push_back({event.end, static_cast<uint32_t>(file_size_)});
                    } else if (body_depth && name == "title" && load_toc && !sections.empty()) {
                        if (toc_.size() >= kFb2MaxEntries || !FirmwarePsramCanAllocate(4096)) {
                            reader->input.error = BookReadError::kNoMemory;
                            break;
                        }
                        active_toc = static_cast<int>(toc_.size());
                        toc_.push_back({{}, {}, static_cast<int>(sections.back()),
                                        static_cast<uint16_t>(sections.size() - 1)});
                        title_depth = stack.size();
                    } else if (name == "binary" && stack.size() == 2) {
                        if (binaries_.size() >= kFb2MaxEntries || !FirmwarePsramCanAllocate(4096)) {
                            reader->input.error = BookReadError::kNoMemory;
                            break;
                        }
                        binaries_.push_back({Fb2Attribute(event.value, "id"), event.end, 0});
                        binary = true;
                    }
                } else {
                    if (stack.empty() || event.name != stack.back()) {
                        reader->input.error = BookReadError::kInvalidData;
                        break;
                    }
                    if (author_depth && (name == "first-name" || name == "middle-name" ||
                        name == "last-name" || name == "nickname")) {
                        Fb2Trim(author_part);
                        if (!author_part.empty() && author_.size() + author_part.size() < kFb2TextBytes) {
                            if (!author_.empty()) {
                                author_ += ' ';
                            }
                            author_ += author_part;
                        }
                        author_part.clear();
                    }
                    if (author_depth == stack.size()) {
                        author_depth = 0;
                    }
                    if (title_depth == stack.size() && name == "title") {
                        Fb2Trim(toc_[active_toc].title);
                        active_toc = -1;
                        title_depth = 0;
                    } else if (title_depth && name == "p" && active_toc >= 0 &&
                               !toc_[active_toc].title.empty() && toc_[active_toc].title.size() < kFb2TextBytes) {
                        toc_[active_toc].title += ' ';
                    }
                    if (title_info_depth == stack.size()) {
                        title_info_depth = 0;
                    }
                    if (body_depth && name == "section" && !sections.empty()) {
                        sections.pop_back();
                    }
                    if (body_depth == stack.size() && name == "body") {
                        chapters_.back().end = event.begin;
                        body_depth = 0;
                    }
                    if (binary && name == "binary") {
                        binaries_.back().end = event.begin;
                        binary = false;
                    }
                    stack.pop_back();
                }
            }
            if (reader->input.error == BookReadError::kNone && root && body_seen && stack.empty() &&
                reader->input.offset == file_size_) {
                Fb2Trim(title_);
                error_ = BookReadError::kNone;
                ESP_LOGI(kFb2Tag, "operation=open result=ok sources=%u toc=%u images=%u encoding=%d",
                         static_cast<unsigned>(chapters_.size()), static_cast<unsigned>(toc_.size()),
                         static_cast<unsigned>(binaries_.size()), encoding_);
                return true;
            }
            error_ = reader->input.error == BookReadError::kNone ? BookReadError::kInvalidData : reader->input.error;
        }
    }
    if (error_ != BookReadError::kCancelled) {
        ESP_LOGE(kFb2Tag, "operation=open result=failed error=%d", static_cast<int>(error_));
    }
    Close();
    return false;
} catch (const std::bad_alloc&) {
    error_ = BookReadError::kNoMemory;
    ESP_LOGE(kFb2Tag, "operation=open stage=allocate result=no_memory");
    Close();
    return false;
}

struct Fb2Document::ImageStream {
    Fb2Input input;
    uint32_t bits = 0;
    int count = 0;
    int padding = 0;

    static size_t Read(void* context, uint8_t* bytes, size_t size) {
        auto& stream = *static_cast<ImageStream*>(context);
        size_t written = 0;
        while (written < size) {
            const int cp = stream.input.Codepoint();
            if (cp < 0) {
                const int expected = stream.count == 0 ? 0 : stream.count == 2 ? 1 : stream.count == 4 ? 2 : -1;
                if (stream.input.error == BookReadError::kNone &&
                    (expected < 0 || stream.padding != expected || (stream.bits & ((1u << stream.count) - 1)) != 0)) {
                    stream.input.error = BookReadError::kInvalidData;
                }
                break;
            }
            if (cp == ' ' || cp == '\r' || cp == '\n' || cp == '\t') {
                continue;
            }
            if (cp == '=') {
                if (++stream.padding > 2 || (stream.count != 2 && stream.count != 4)) {
                    stream.input.error = BookReadError::kInvalidData;
                    break;
                }
                continue;
            }
            const int value = cp >= 'A' && cp <= 'Z' ? cp - 'A' :
                              cp >= 'a' && cp <= 'z' ? cp - 'a' + 26 :
                              cp >= '0' && cp <= '9' ? cp - '0' + 52 : cp == '+' ? 62 : cp == '/' ? 63 : -1;
            if (value < 0 || stream.padding) {
                stream.input.error = BookReadError::kInvalidData;
                break;
            }
            stream.bits = (stream.bits << 6) | value;
            stream.count += 6;
            if (stream.count >= 8) {
                stream.count -= 8;
                if (bytes) {
                    bytes[written] = static_cast<uint8_t>(stream.bits >> stream.count);
                }
                ++written;
            }
        }
        return written;
    }
};

bool Fb2Document::StreamChapterBlocks(int chapter, const ContentBlockSink& sink, const HtmlAnchorSink& anchors,
                                      const std::atomic<bool>* cancelled) try {
    if (detached_ || chapter < 0 || static_cast<size_t>(chapter) >= chapters_.size() || !sink) {
        error_ = detached_ ? BookReadError::kFileIo : BookReadError::kInvalidData;
        return false;
    }
    auto reader = std::make_unique<Fb2XmlReader>();
    const auto& range = chapters_[chapter];
    if (!reader->input.Open(path_.c_str(), range.begin, range.end, encoding_)) {
        error_ = reader->input.error;
        ESP_LOGE(kFb2Tag, "operation=read stage=open error=%d", static_cast<int>(error_));
        return false;
    }
    reader->input.cancelled = cancelled;
    ChapterBlockWriter writer(sink, kFb2TextBytes);
    bool paragraph = false;
    Fb2XmlEvent event;
    error_ = BookReadError::kNone;
    while (reader->Next(event)) {
        if (!event.tag) {
            if (paragraph) {
                for (char c : event.value) {
                    if (!writer.Text(c == '\r' ? ' ' : c)) {
                        error_ = Fb2Cancelled(cancelled) ? BookReadError::kCancelled : BookReadError::kNone;
                        return false;
                    }
                }
            }
            continue;
        }
        if (!event.closing && anchors) {
            const std::string id = Fb2Attribute(event.value, "id");
            if (!id.empty()) {
                anchors(id, writer.source_block_, writer.source_offset_ + writer.text_.size());
            }
        }
        const auto name = Fb2LocalName(event.name);
        const bool para = name == "p" || name == "v" || name == "subtitle" || name == "text-author" ||
                          name == "date" || name == "td" || name == "th";
        const bool standalone = !event.closing && (name == "image" || name == "empty-line");
        if (!para && name != "title" && !standalone) {
            continue;
        }
        if (!writer.Emit(false)) {
            return false;
        }
        if (para) {
            paragraph = !event.closing;
        } else if (name == "title") {
            writer.in_heading_ = !event.closing;
        } else if (name == "image") {
            std::string href = Fb2Attribute(event.value, "href");
            if (!href.empty() && href.front() == '#') {
                int width = 0, height = 0;
                if (auto stream = OpenImage(href.c_str(), cancelled)) {
                    ReadImageDimensions(ImageStream::Read, stream.get(), &width, &height);
                }
                if (!writer.EmitImage(std::move(href), width, height)) {
                    return false;
                }
            }
        }
    }
    error_ = reader->input.error;
    if (error_ != BookReadError::kNone) {
        if (error_ != BookReadError::kCancelled) {
            ESP_LOGE(kFb2Tag, "operation=read source=%d error=%d", chapter, static_cast<int>(error_));
        }
        return false;
    }
    return writer.Emit(false);
} catch (const std::bad_alloc&) {
    error_ = BookReadError::kNoMemory;
    ESP_LOGE(kFb2Tag, "operation=read stage=allocate result=no_memory");
    return false;
}

std::unique_ptr<Fb2Document::ImageStream> Fb2Document::OpenImage(const char* href, const std::atomic<bool>* cancelled) {
    const char* id = href[0] == '#' ? href + 1 : href;
    const auto found = std::find_if(binaries_.begin(), binaries_.end(), [&](const BinaryRange& item) {
        return item.id == id;
    });
    if (found == binaries_.end()) {
        error_ = BookReadError::kInvalidData;
        ESP_LOGW(kFb2Tag, "operation=image result=missing_resource");
        return nullptr;
    }
    auto stream = std::make_unique<ImageStream>();
    if (!stream->input.Open(path_.c_str(), found->begin, found->end, encoding_)) {
        error_ = stream->input.error;
        ESP_LOGE(kFb2Tag, "operation=image stage=open error=%d", static_cast<int>(error_));
        return nullptr;
    }
    stream->input.cancelled = cancelled;
    return stream;
}

bool Fb2Document::DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                                      const std::atomic<bool>* cancelled) try {
    out.Reset();
    if (!href || detached_ || Fb2Cancelled(cancelled)) {
        error_ = Fb2Cancelled(cancelled) ? BookReadError::kCancelled : BookReadError::kFileIo;
        return false;
    }
    auto stream = OpenImage(href, cancelled);
    if (!stream) {
        return false;
    }
    const auto begin = stream->input.offset;
    uint8_t head[8];
    const size_t count = ImageStream::Read(stream.get(), head, sizeof(head));
    if (count == sizeof(head) && !stream->input.Seek(begin)) {
        error_ = stream->input.error;
        ESP_LOGE(kFb2Tag, "operation=image stage=rewind error=%d", static_cast<int>(error_));
        return false;
    }
    stream->bits = stream->count = stream->padding = 0;
    ImageDecodeError decode_error = ImageDecodeError::kUnsupported;
    bool ok = false;
    if (count == sizeof(head) && head[0] == 0xff && head[1] == 0xd8) {
        ok = DecodeJpegStreamToL8({stream.get(), ImageStream::Read}, max_w, max_h, out, ReaderImageCancelled,
                                  const_cast<std::atomic<bool>*>(cancelled), &decode_error);
    } else if (count == sizeof(head) && std::memcmp(head, "\x89PNG\r\n\x1a\n", 8) == 0) {
        ok = DecodePngStreamToL8({stream.get(), ImageStream::Read}, max_w, max_h, out, ReaderImageCancelled,
                                 const_cast<std::atomic<bool>*>(cancelled), &decode_error);
    }
    if (ok) {
        // 解码器可能在图像结束标记处停止，仍需核对剩余 Base64 的填充及尾部数据。
        while (ImageStream::Read(stream.get(), nullptr, 512) != 0) {
        }
    }
    error_ = stream->input.error;
    if (!ok || error_ != BookReadError::kNone) {
        if (Fb2Cancelled(cancelled)) {
            error_ = BookReadError::kCancelled;
        } else {
            if (error_ == BookReadError::kNone) {
                error_ = decode_error == ImageDecodeError::kNoMemory ? BookReadError::kNoMemory :
                         decode_error == ImageDecodeError::kUnsupported ? BookReadError::kUnsupported : BookReadError::kInvalidData;
            }
            ESP_LOGW(kFb2Tag, "operation=image result=failed error=%d decoder=%d",
                     static_cast<int>(error_), static_cast<int>(decode_error));
        }
        out.Reset();
        return false;
    }
    return true;
} catch (const std::bad_alloc&) {
    error_ = BookReadError::kNoMemory;
    ESP_LOGE(kFb2Tag, "operation=image stage=allocate result=no_memory");
    out.Reset();
    return false;
}
