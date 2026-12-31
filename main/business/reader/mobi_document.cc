#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <new>
#include <utility>
#include <esp_log.h>
#include "infra/image/image_geometry.h"
#include "infra/image/image_stream.h"
#include "infra/image/jpeg/progressive_jpeg.h"
#include "book_library.h"
#include "html_content.h"
#include "mobi_document.h"
#include "text_encoding.h"

static constexpr const char* TAG = "MobiDoc";
static constexpr size_t kChunkSize = 2048; // 同时覆盖 PalmDOC 的 11 位回溯距离
static constexpr uint32_t kNone = 0xFFFFFFFFu;

// 先按 h1 暂分章节，遇到有效分页符后改用分页符。
struct MobiDocument::ChapterScanner {
    MobiDocument* probe; // 可直接用当前标记判定单图页时借用文档
    size_t checked = 0;
    std::vector<Chapter> chapters;
    Chapter current{1, 0, 0};
    Chapter marker;
    uint32_t start = 0, tag_start = 0;
    bool page_breaks = false, content = false, has_image = false;
    bool single_images = true;
    std::string tag, page;

    explicit ChapterScanner(MobiDocument* owner) : probe(owner) {}

    void FinishChapter(uint32_t end, bool last = false) {
        if (content || (last && chapters.empty())) {
            current.length = end - start;
            if (probe && single_images) {
                single_images = probe->IsSingleImagePage(checked, {page.data(), current.length}, &probe->flow_images_);
                ++checked;
            }
            chapters.push_back(current);
        }
        if (probe && single_images) {
            page.erase(0, end - start);
        }
    }

    void Feed(std::string_view bytes, uint32_t record, uint32_t offset, uint32_t base) {
        for (size_t i = 0; i < bytes.size(); ++i) {
            const unsigned char c = bytes[i];
            // 短图页在索引时直接判定，超出窗口后改用流式检查，不限制章节长度。
            if (probe && single_images) {
                page.push_back(c);
                if (page.size() == kChunkSize) {
                    probe = nullptr;
                }
            }
            if (c == '<') {
                tag = "<";
                tag_start = base + i;
                marker = {record, offset + static_cast<uint32_t>(i), 0};
            } else if (tag.empty()) {
                if (!content && !std::isspace(c) && c != 0xA0) {
                    content = true;
                }
            } else if (c != '>') {
                if (tag.size() < sizeof("<mbp:pagebreak") - 1) {
                    tag.push_back(std::tolower(c));
                }
            } else {
                const bool page_break = tag == "<mbp:pagebreak";
                const bool heading = !page_breaks && tag.compare(0, 3, "<h1") == 0;
                if (tag.compare(0, 4, "<img") == 0 || tag.compare(0, 6, "<image") == 0) {
                    has_image = true;
                    content = true;
                }
                tag.clear();
                if (!tag_start || (!page_break && !heading)) {
                    continue;
                }
                if (page_break && !page_breaks) {
                    page_breaks = true;
                    if (start) {
                        probe = nullptr;
                        checked = 0;
                        single_images = true;
                        content = content || !chapters.empty();
                        chapters.clear();
                        current = {1, 0, 0};
                        start = 0;
                    }
                }
                FinishChapter(tag_start);
                current = marker;
                start = tag_start;
                content = false;
            }
        }
    }
};

static uint16_t Be16(const uint8_t* p) {
    return static_cast<uint16_t>((p[0] << 8) | p[1]);
}

static uint32_t Be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

// 所有偏移均相对当前记录。字典、分段表和正文交替读同一文件时分别定位。
struct MobiDocument::Record {
    MobiDocument* doc = nullptr;
    uint32_t start = 0;
    uint32_t size = 0;

    bool Read(uint32_t offset, void* dest, size_t length) const {
        if (offset > size || length > size - offset) {
            return false;
        }
        const long pos = start + offset;
        FILE* fp = doc->fp_;
        if ((std::ftell(fp) != pos && std::fseek(fp, pos, SEEK_SET) != 0) ||
            std::fread(dest, 1, length, fp) != length) {
            doc->error_ = BookReadError::kFileIo;
            return false;
        }
        return true;
    }

    static size_t Consume(void* context, uint8_t* bytes, size_t count) {
        auto& record = *static_cast<Record*>(context);
        count = std::min<size_t>(count, record.size);
        if (bytes && count && !record.Read(0, bytes, count)) {
            return 0;
        }
        record.start += count;
        record.size -= count;
        return count;
    }

    bool StripTrailing(uint32_t flags) {
        for (int bit = 15; bit >= 0; --bit) {
            if (!(flags & (1u << bit))) {
                continue;
            }
            uint8_t tail[5];
            const uint32_t n = std::min<uint32_t>(size, sizeof(tail));
            if (!n || !Read(size - n, tail, n)) {
                return false;
            }
            uint64_t length = (tail[n - 1] & 3) + 1;
            if (bit) {
                // 逆向读取大端变长整数，最高位标记起始字节。
                length = 0;
                for (uint32_t i = 0; i < n; ++i) {
                    const uint8_t b = tail[n - i - 1];
                    length |= static_cast<uint64_t>(b & 0x7F) << (7 * i);
                    if (b & 0x80) {
                        break;
                    }
                }
            }
            if (!length || length > size) {
                return false;
            }
            size -= length;
        }
        return true;
    }
};

struct MobiDocument::HuffDict {
    struct Dictionary {
        Record record;
        uint32_t first;
        uint32_t count;
    };
    uint8_t prefix[256][4]; // 8 位前缀对应的初始码长、终止位和最大码值
    uint8_t ranges[32][8];  // 各码长的最小、最大码值
    std::vector<Dictionary> dictionaries;

    // CDIC 的偏移表和短语共用可替换的缓存页，未引用的数据不随字典常驻。
    struct Page {
        uint32_t start = kNone;
        uint8_t bytes[kChunkSize];
    };
    std::unique_ptr<Page> pages[8];

    bool Read(const Record& record, uint32_t offset, void* dest, size_t length) {
        if (offset > record.size || length > record.size - offset) {
            return false;
        }
        const size_t within = offset % kChunkSize;
        if (length > kChunkSize - within) {
            return record.Read(offset, dest, length);
        }
        const uint32_t base = offset - within;
        const uint32_t start = record.start + base;
        auto& page = pages[(start / kChunkSize) % std::size(pages)];
        if (!page) {
            page = std::make_unique<Page>();
        }
        if (page->start != start) {
            page->start = kNone;
            if (!record.Read(base, page->bytes, std::min<size_t>(kChunkSize, record.size - base))) {
                return false;
            }
            page->start = start;
        }
        std::memcpy(dest, page->bytes + within, length);
        return true;
    }
};

MobiDocument::MobiDocument() = default;

MobiDocument::~MobiDocument() {
    DetachSd();
}

void MobiDocument::Close() {
    DetachSd();
    ClearMetadata();
    records_.clear();
    chapters_.clear();
    page_images_ = false;
    flow_images_.clear();
    huff_.reset();
    kf8_ = false;
}

void MobiDocument::DetachSd() {
    resume_.reset();
    if (fp_) {
        std::fclose(fp_);
        fp_ = nullptr;
    }
}

bool MobiDocument::ReattachSd() {
    if (fp_) {
        return true;
    }
    if (path_.empty()) {
        return false;
    }
    fp_ = std::fopen(path_.c_str(), "rb");
    if (!fp_) {
        error_ = BookReadError::kFileIo;
        return false;
    }
    return true;
}

bool MobiDocument::Open(const char* path, bool load_toc) try {
    Close();
    if (!OpenHeader(path)) {
        ESP_LOGE(TAG, "operation=open stage=header error=%d", static_cast<int>(error_));
        Close();
        return false;
    }
    // 双格式书优先索引 KF8 正文，失败时回到首个记录。
    bool ok = true;
    if (kf8_boundary_ < records_.size() && (!load_toc || !kf8_)) {
        ok = ParseHeader(kf8_boundary_);
        if (ok) {
            ok = load_toc ? kf8_ && IndexBody() : !cover_href_.empty();
        }
        if (!ok) {
            ESP_LOGW(TAG, "operation=open stage=kf8 error=%d action=use_primary", static_cast<int>(error_));
            error_ = BookReadError::kInvalidData;
            ok = ParseHeader(0) && (!load_toc || IndexBody());
        }
    } else if (load_toc) {
        ok = IndexBody();
    }
    if (!ok) {
        ESP_LOGE(TAG, "operation=open stage=index compression=%u error=%d", static_cast<unsigned>(compression_),
                 static_cast<int>(error_));
        Close();
        return false;
    }
    error_ = BookReadError::kNone;
    return true;
} catch (const std::bad_alloc&) {
    error_ = BookReadError::kNoMemory;
    ESP_LOGE(TAG, "operation=open stage=allocation");
    Close();
    return false;
}

bool MobiDocument::OpenHeader(const char* path) {
    error_ = BookReadError::kInvalidData;
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
    path_ = path;
    if (!ReattachSd() || std::fseek(fp_, 0, SEEK_END) != 0) {
        error_ = BookReadError::kFileIo;
        return false;
    }
    const long size = std::ftell(fp_);
    if (size < 0) {
        error_ = BookReadError::kFileIo;
        return false;
    }
    file_size_ = static_cast<uint32_t>(size);
    const Record file{this, 0, file_size_};
    uint8_t header[78];
    if (!file.Read(0, header, sizeof(header))) {
        return false;
    }
    const size_t count = Be16(header + 76);
    if (!count || (std::memcmp(header + 60, "BOOKMOBI", 8) && std::memcmp(header + 60, "TEXtREAd", 8))) {
        return false;
    }
    // 每条索引 8 字节，仅保留前 4 字节的文件偏移。
    records_.resize(count);
    uint8_t entries[32][8];
    for (size_t i = 0; i < count;) {
        const size_t n = std::min(count - i, std::size(entries));
        if (!file.Read(sizeof(header) + i * sizeof(entries[0]), entries, n * sizeof(entries[0]))) {
            return false;
        }
        for (size_t j = 0; j < n; ++j, ++i) {
            records_[i] = Be32(entries[j]);
            if (records_[i] >= file_size_ || (i && records_[i] < records_[i - 1])) {
                return false;
            }
        }
    }
    return ParseHeader(0);
}

bool MobiDocument::OpenRecord(uint32_t index, Record& out) {
    if (index >= records_.size() || !ReattachSd()) {
        return false;
    }
    const uint32_t start = records_[index];
    const uint32_t end = index + 1 < records_.size() ? records_[index + 1] : file_size_;
    out = {this, start, end - start};
    return true;
}

bool MobiDocument::ParseHeader(uint32_t record) {
    Record header;
    if (!OpenRecord(record, header) || header.size < 16) {
        return false;
    }
    // 固定字段只用到 extra_flags，书名和 EXTH 按记录内偏移另读。
    uint8_t rec0[244]{};
    if (!header.Read(0, rec0, std::min<size_t>(sizeof(rec0), header.size))) {
        return false;
    }
    author_.clear();
    language_.clear();
    cover_href_.clear();
    huff_.reset();
    huff_record_ = kNone;
    extra_flags_ = 0;
    first_image_ = kNone;
    fdst_record_ = kNone;
    kf8_boundary_ = kNone;
    kf8_ = false;
    encoding_ = 65001;
    header_record_ = record;
    compression_ = Be16(rec0);
    text_length_ = Be32(rec0 + 4);
    text_records_ = Be16(rec0 + 8);
    if (Be16(rec0 + 12) != 0) {
        error_ = BookReadError::kUnsupported;
        return false;
    }
    if (text_records_ == 0 || header_record_ + text_records_ >= records_.size()) {
        return false;
    }
    title_ = TitleFromPath(path_.c_str());
    if (header.size >= 20 && std::memcmp(rec0 + 16, "MOBI", 4) == 0) {
        const uint32_t header_length = Be32(rec0 + 20);
        if (header_length < 24 || header_length > header.size - 16) {
            return false;
        }
        const uint32_t exth_start = 16 + header_length;
        const auto field = [&](size_t offset, uint32_t fallback = 0) {
            return offset + 4 <= exth_start ? Be32(rec0 + offset) : fallback;
        };
        const auto read_text = [&](uint32_t offset, uint32_t size, std::string& result) {
            if (size > result.max_size()) {
                ESP_LOGW(TAG, "operation=metadata stage=string_size action=skip");
                return true;
            }
            try {
                std::string text(size, '\0');
                if (!header.Read(offset, text.data(), size)) {
                    return false;
                }
                result = DecodeText(std::move(text));
            } catch (const std::bad_alloc&) {
                ESP_LOGW(TAG, "operation=metadata stage=allocation bytes=%u action=skip", unsigned(size));
            }
            return true;
        };
        encoding_ = field(28, 65001);
        first_image_ = field(108, kNone);
        huff_record_ = field(112, kNone);
        huff_count_ = field(116);
        const uint32_t name_off = field(84);
        const uint32_t name_len = field(88);
        if (name_len && name_off <= header.size && name_len <= header.size - name_off &&
            !read_text(name_off, name_len, title_)) {
            return false;
        }
        if (header_length >= 0xE4) {
            extra_flags_ = Be16(rec0 + 242);
        }
        kf8_ = field(36) >= 8;
        if (kf8_) {
            fdst_record_ = field(192, kNone);
        }
        uint8_t data[12];
        if ((field(128) & 0x40) && header.size - exth_start >= sizeof(data)) {
            if (!header.Read(exth_start, data, sizeof(data))) {
                return false;
            }
            const uint32_t length = Be32(data + 4);
            const uint32_t count = std::memcmp(data, "EXTH", 4) == 0 ? Be32(data + 8) : 0;
            if (count && (length < 12 || length > header.size - exth_start)) {
                return false;
            }
            uint32_t pos = exth_start + 12;
            const uint32_t end = count ? exth_start + length : pos;
            for (uint32_t i = 0; i < count && end - pos >= 8; ++i) {
                if (!header.Read(pos, data, 8)) {
                    return false;
                }
                const uint32_t type = Be32(data), len = Be32(data + 4);
                if (len < 8 || len > end - pos) {
                    break;
                }
                if ((type == 100 && author_.empty()) || (type == 503 && len > 8) ||
                    (type == 524 && language_.empty())) {
                    auto& value = type == 100 ? author_ : type == 503 ? title_ : language_;
                    if (!read_text(pos + 8, len - 8, value)) {
                        return false;
                    }
                } else if ((type == 121 || (type == 201 && first_image_ != kNone)) && len >= 12) {
                    if (!header.Read(pos + 8, data, 4)) {
                        return false;
                    }
                    if (type == 121) {
                        kf8_boundary_ = Be32(data);
                    } else {
                        cover_href_ = MobiImageHref(Be32(data) + 1);
                    }
                }
                pos += len;
            }
        }
        if (language_.empty()) {
            const auto locale = field(92) & 0xFF;
            language_ = locale == 4 ? "zh" : locale == 9 ? "en" : "";
        }
    }
    if (cover_href_.empty() && first_image_ < records_.size()) {
        cover_href_ = MobiImageHref(1);
    }
    return true;
}

// 解压状态只在同一条记录的分块间延续。输出缓冲也作为 PalmDOC 的滑动窗口。
struct MobiDocument::TextStream {
    Record record;
    uint32_t number = 0, base = 0; // 正文记录号和当前输出窗口的解压偏移
    uint32_t pos = 0;
    uint8_t input[kChunkSize];
    uint8_t output[kChunkSize];
    size_t used = 0;
    uint32_t distance = 0;
    unsigned pending = 0;
    uint8_t next = 0;

    struct Frame {
        const Record* source;
        uint32_t pos;
        uint32_t end;
        uint32_t index;
        bool literal;
        uint64_t window = 0;
        unsigned bits = 0;
    };
    std::vector<Frame> stack;

    bool Next(uint8_t& byte) {
        if (pos >= record.size) {
            return false;
        }
        if (pos % kChunkSize == 0 && !record.Read(pos, input, std::min<size_t>(kChunkSize, record.size - pos))) {
            return false;
        }
        byte = input[pos++ % kChunkSize];
        return true;
    }

    bool PalmDoc(size_t limit, uint32_t offset) {
        while (used < limit && (pending || pos < record.size)) {
            if (pending) {
                if (distance) {
                    next = output[(used + kChunkSize - distance) % kChunkSize];
                } else if (next == 0 && !Next(next)) {
                    return false;
                }
                output[used++] = next;
                next = 0;
                --pending;
                continue;
            }
            uint8_t c;
            if (!Next(c)) {
                return false;
            }
            distance = 0;
            if (c && c <= 8) {
                pending = c;
            } else if (c <= 0x7F) {
                output[used++] = c;
            } else if (c <= 0xBF) {
                uint8_t low;
                if (!Next(low)) {
                    return false;
                }
                distance = ((c & 0x3F) << 5) | (low >> 3);
                if (!distance || distance > offset + used) {
                    return false;
                }
                pending = (low & 7) + 3;
            } else {
                output[used++] = ' ';
                next = c ^ 0x80;
                pending = 1;
            }
        }
        return true;
    }

    bool PushPhrase(HuffDict& dict, uint32_t index) {
        const auto& tables = dict.dictionaries;
        const auto it = std::lower_bound(tables.begin(), tables.end(), index,
            [](const auto& table, uint32_t value) { return table.first + table.count <= value; });
        if (it == tables.end()) {
            return false;
        }
        uint8_t bytes[2];
        if (!dict.Read(it->record, 16 + 2 * (index - it->first), bytes, 2)) {
            return false;
        }
        const uint32_t offset = 16 + Be16(bytes);
        if (!dict.Read(it->record, offset, bytes, 2)) {
            return false;
        }
        const uint32_t end = offset + 2 + (Be16(bytes) & 0x7FFF);
        const bool literal = (bytes[0] & 0x80) != 0;
        if (end > it->record.size) {
            return false;
        }
        // 仅拒绝当前展开路径上的循环引用，深层合法短语不占用任务栈。
        if (!literal && std::any_of(stack.begin(), stack.end(), [index](const Frame& f) { return f.index == index; })) {
            return false;
        }
        stack.push_back({&it->record, offset + 2, end, index, literal});
        return true;
    }

    bool Huff(HuffDict& dict, size_t limit) {
        while (used < limit && !stack.empty()) {
            auto& frame = stack.back();
            if (frame.literal) {
                const size_t n = std::min<size_t>(limit - used, frame.end - frame.pos);
                if (!dict.Read(*frame.source, frame.pos, output + used, n)) {
                    return false;
                }
                used += n;
                frame.pos += n;
                if (frame.pos == frame.end) {
                    stack.pop_back();
                }
                continue;
            }
            while (frame.bits < 32 && frame.pos < frame.end) {
                uint8_t byte;
                const bool ok = frame.source ? dict.Read(*frame.source, frame.pos, &byte, 1) : Next(byte);
                if (!ok) {
                    return false;
                }
                ++frame.pos;
                frame.window = (frame.window << 8) | byte;
                frame.bits += 8;
            }
            const uint32_t code = frame.bits >= 32 ? frame.window >> (frame.bits - 32)
                                                   : frame.window << (32 - frame.bits);
            const uint32_t prefix = Be32(dict.prefix[code >> 24]);
            unsigned length = prefix & 31;
            uint32_t maxcode = prefix >> 8;
            if (!(prefix & 0x80)) {
                while (length < 32 && (code >> (32 - length)) < Be32(dict.ranges[length - 1])) {
                    ++length;
                }
                maxcode = Be32(dict.ranges[length - 1] + 4);
            }
            if (frame.bits < length) {
                stack.pop_back();
                continue;
            }
            frame.bits -= length;
            const uint32_t value = code >> (32 - length);
            if (value > maxcode || !PushPhrase(dict, maxcode - value)) {
                return false;
            }
        }
        return true;
    }
};

bool MobiDocument::StreamText(int chapter, const TextSink& sink, const std::atomic<bool>* cancelled) {
    // 仅在同一压缩记录内向前读取时续用窗口。取消、消费提前停止或换记录后丢弃旧状态。
    auto stream = resume_ ? std::move(resume_) : std::make_unique<TextStream>();
    auto& s = *stream;
    const bool indexing = chapter < 0;
    const Chapter range = indexing ? Chapter{1, 0, text_length_} : chapters_[chapter];
    // 未声明长度时读到记录结束，索引扫描负责检查 32 位偏移溢出。
    uint64_t remaining = range.length ? range.length : uint64_t(UINT32_MAX) + 1;
    size_t since_yield = 0;
    for (uint32_t i = range.record; i <= text_records_; ++i) {
        uint32_t skip = i == range.record ? range.offset : 0;
        if (s.number != i || skip < s.base + s.used) {
            if (!OpenRecord(header_record_ + i, s.record) || !s.record.StripTrailing(extra_flags_)) {
                return false;
            }
            s.number = i;
            s.pos = compression_ == 1 ? skip : 0;
            s.base = s.pos;
            if (s.pos > s.record.size) {
                return false;
            }
            s.used = 0;
            s.pending = 0;
            s.next = 0;
            if (huff_) {
                s.stack.clear();
                s.stack.push_back({nullptr, 0, s.record.size, kNone, false});
            }
        }
        skip -= s.base + s.used;
        while (true) {
            if (!ContinueReading(cancelled, since_yield, 64 * 1024)) {
                return false;
            }
            if (s.used == kChunkSize) {
                s.base += kChunkSize;
                s.used = 0;
            }
            const size_t start = s.used;
            const size_t limit = std::min<uint64_t>(kChunkSize, remaining + skip + start);
            bool ok;
            if (compression_ == 1) {
                s.used = std::min<size_t>(limit, s.record.size - s.pos);
                ok = !s.used || s.record.Read(s.pos, s.output, s.used);
                s.pos += s.used;
            } else {
                ok = huff_ ? s.Huff(*huff_, limit) : s.PalmDoc(limit, s.base);
            }
            if (!ok) {
                ESP_LOGE(TAG, "operation=stream stage=record record=%u error=%d", unsigned(i), int(error_));
                return false;
            }
            const size_t ignored = std::min<size_t>(skip, s.used - start);
            skip -= ignored;
            const size_t begin = start + ignored;
            const size_t count = s.used - begin;
            remaining -= count;
            const auto* data = reinterpret_cast<const char*>(s.output + begin);
            if (count && !sink({data, count}, i, s.base + begin, !remaining)) {
                return false;
            }
            if (!remaining) {
                if (!indexing && compression_ != 1 && chapter + 1 < SpineCount() &&
                    chapters_[chapter + 1].record == i) {
                    resume_ = std::move(stream);
                }
                return true;
            }
            since_yield += s.used - start;
            if (s.used < limit) {
                if (skip) {
                    return false;
                }
                break;
            }
        }
    }
    return indexing;
}

// 仅保存跨块的前缀进度和编号，段尾将最后一个编号一并提交。
struct MobiFlowScanner {
    size_t matched = 0;
    uint32_t image = 0;

    void Feed(std::string_view bytes, bool last, uint32_t flow, HtmlFlowImages& images) {
        constexpr std::string_view prefix = "kindle:embed:";
        for (size_t i = 0; i < bytes.size() + size_t(last); ++i) {
            const auto c = i < bytes.size() ? std::tolower(static_cast<unsigned char>(bytes[i])) : 0;
            if (matched == prefix.size()) {
                if (AppendKindleDigit(image, c)) {
                    continue;
                }
                if (image && image != kNone) {
                    images.push_back({flow, image});
                }
                image = 0;
                matched = 0;
            }
            matched = c == prefix[matched] ? matched + 1 : c == prefix.front();
        }
    }
};

bool MobiDocument::PrepareText() {
    if (compression_ == 17480) {
        return LoadHuff();
    }
    if (compression_ == 1 || compression_ == 2) {
        return true;
    }
    error_ = BookReadError::kUnsupported;
    return false;
}

bool MobiDocument::IndexBody() {
    if (!PrepareText()) {
        return false;
    }
    flow_images_.clear();
    // FDST 首段是正文，其余段仅用于解析资源，不能再次进入章节排版。
    Record fdst;
    uint8_t entry[12];
    uint32_t table = 0, flow_count = 0;
    uint32_t main_end = text_length_ ? text_length_ : UINT32_MAX;
    if (kf8_ && fdst_record_ < records_.size() && OpenRecord(fdst_record_, fdst) &&
        fdst.Read(0, entry, sizeof(entry)) && !std::memcmp(entry, "FDST", 4)) {
        table = Be32(entry + 4);
        const uint32_t count = Be32(entry + 8);
        if (count >= 2 && table >= 12 && table <= fdst.size && count <= (fdst.size - table) / 8 &&
            fdst.Read(table, entry, 8) && Be32(entry) == 0) {
            const auto end = Be32(entry + 4);
            if (end && end <= main_end) {
                main_end = end;
                flow_count = count;
            }
        }
    }
    if (error_ == BookReadError::kFileIo) {
        return false;
    }

    // 附属分段映射和非 UTF-8 正文需等索引完成后才能准确解析。
    ChapterScanner scanner(!flow_count && encoding_ == 65001 ? this : nullptr);
    MobiFlowScanner resources;
    Utf8Probe probe;
    bool probe_utf8 = encoding_ != 65001;
    uint32_t flow = 1;
    uint32_t total = 0, flow_begin = 0, flow_end = 0;
    const auto scan = [&](std::string_view bytes, uint32_t record, uint32_t offset, bool) {
        if (bytes.size() > UINT32_MAX - total) {
            error_ = BookReadError::kUnsupported;
            return false;
        }
        if (total < main_end) {
            const auto body = bytes.substr(0, main_end - total);
            scanner.Feed(body, record, offset, total);
            probe_utf8 = probe_utf8 && probe.Feed(reinterpret_cast<const uint8_t*>(body.data()), body.size());
        }
        const uint32_t end = total + bytes.size();
        while (end > main_end && flow < flow_count) {
            if (!flow_end) {
                if (!fdst.Read(table + flow * 8, entry, 8)) {
                    return false;
                }
                flow_begin = Be32(entry);
                flow_end = Be32(entry + 4);
            }
            const auto begin = std::max(total, flow_begin);
            if (begin >= end) {
                break;
            }
            if (begin < flow_end) {
                resources.Feed(bytes.substr(begin - total, flow_end - begin), flow_end <= end, flow, flow_images_);
            }
            if (flow_end > end) {
                break;
            }
            flow_end = 0;
            ++flow;
        }
        total = end;
        return true;
    };
    if (!StreamText(-1, scan) || !total) {
        return false;
    }
    scanner.FinishChapter(std::min(total, main_end), true);
    chapters_ = std::move(scanner.chapters);
    if (probe_utf8 && !probe.remaining) {
        encoding_ = 65001;
    }
    page_images_ = scanner.has_image && scanner.single_images;
    for (size_t i = scanner.checked; page_images_ && i < chapters_.size(); ++i) {
        page_images_ = IsSingleImagePage(i);
    }
    return true;
}

bool MobiDocument::LoadHuff() {
    if (huff_record_ >= records_.size() || huff_count_ < 2 || huff_count_ > records_.size() - huff_record_) {
        return false;
    }
    Record record;
    uint8_t header[16];
    if (!OpenRecord(huff_record_, record) || !record.Read(0, header, sizeof(header)) ||
        std::memcmp(header, "HUFF", 4) != 0) {
        return false;
    }
    huff_ = std::make_unique<HuffDict>();
    if (!record.Read(Be32(header + 8), huff_->prefix, sizeof(huff_->prefix)) ||
        !record.Read(Be32(header + 12), huff_->ranges, sizeof(huff_->ranges))) {
        return false;
    }
    for (const auto& prefix : huff_->prefix) {
        if (!(prefix[3] & 31)) {
            return false;
        }
    }
    uint32_t first = 0;
    for (uint32_t i = 1; i < huff_count_; ++i) {
        if (!OpenRecord(huff_record_ + i, record) || !record.Read(0, header, sizeof(header)) ||
            std::memcmp(header, "CDIC", 4) != 0) {
            return false;
        }
        const uint32_t phrases = Be32(header + 8), bits = Be32(header + 12);
        if (phrases < first) {
            return false;
        }
        const uint32_t n = bits >= 32 ? phrases - first : std::min<uint32_t>(1u << bits, phrases - first);
        if (n > (record.size - 16) / 2) {
            return false;
        }
        if (n) {
            huff_->dictionaries.push_back({record, first, n});
            first += n;
        }
    }
    return first != 0;
}

// GB18030 的多字节序列以数字作为第二字节时需要四字节，只保留跨块的残缺字符。
static size_t ConvertMobiText(std::string_view text, uint32_t encoding, bool last, std::string& out) {
    const bool gb = encoding == 936 || encoding == 54936;
    const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
    size_t pos = 0;
    while (pos < text.size()) {
        uint32_t cp = bytes[pos];
        if (gb && cp >= 0x80) {
            if (!last && cp >= 0x81 && cp <= 0xFE && text.size() - pos < 4 &&
                (pos + 1 == text.size() || std::isdigit(bytes[pos + 1]))) {
                break;
            }
            pos += Gb18030Next(bytes + pos, text.size() - pos, &cp);
        } else {
            ++pos;
        }
        AppendUtf8(out, cp);
    }
    return pos;
}

std::string MobiDocument::DecodeText(std::string in) const {
    const auto* bytes = reinterpret_cast<const uint8_t*>(in.c_str());
    if (encoding_ == 65001 || Utf8Probe{}.Feed(bytes, in.size() + 1)) {
        return in;
    }
    std::string out;
    ConvertMobiText(in, encoding_, true, out);
    return out;
}

bool MobiDocument::ReadChapter(int index, HtmlBlockParser& parser, const std::atomic<bool>* cancelled) {
    parser.flow_images = &flow_images_;
    std::string pending, utf8;
    const auto feed = [&](std::string_view chunk, uint32_t, uint32_t, bool last) {
        if (encoding_ != 65001) {
            if (!pending.empty()) {
                chunk = pending.append(chunk);
            }
            utf8.clear();
            const size_t consumed = ConvertMobiText(chunk, encoding_, last, utf8);
            pending.assign(chunk.substr(consumed));
            chunk = utf8;
        }
        return parser.Feed(reinterpret_cast<const uint8_t*>(chunk.data()), chunk.size());
    };
    return StreamText(index, feed, cancelled);
}

bool MobiDocument::OpenImage(const char* href, Record& image, bool& jpeg, const std::atomic<bool>* abort) {
    if (!href || std::strncmp(href, "mobi/", 5) != 0 || first_image_ >= records_.size() || (abort && abort->load())) {
        return false;
    }
    char* end = nullptr;
    const auto index = std::strtoul(href + 5, &end, 10);
    if (*end || !index || index > records_.size() - first_image_ ||
        !OpenRecord(first_image_ + index - 1, image)) {
        return false;
    }
    // 跳过资源前缀，签名可能跨越两次读取。
    uint8_t head[128];
    while (image.size >= 8 && !(abort && abort->load())) {
        const size_t n = std::min<size_t>(image.size, sizeof(head));
        if (!image.Read(0, head, n)) {
            return false;
        }
        for (size_t i = 0; i + 8 <= n; ++i) {
            jpeg = head[i] == 0xFF && head[i + 1] == 0xD8 && head[i + 2] == 0xFF;
            if (!jpeg && std::memcmp(head + i, "\x89PNG\r\n\x1a\n", 8) != 0) {
                continue;
            }
            Record::Consume(&image, nullptr, i);
            return true;
        }
        Record::Consume(&image, nullptr, n - 7);
    }
    return false;
}

bool MobiDocument::ImageDimensions(const char* href, int* width, int* height, const std::atomic<bool>* cancelled) {
    Record image;
    bool jpeg;
    return OpenImage(href, image, jpeg, cancelled) && ReadImageDimensions(Record::Consume, &image, width, height);
}

bool MobiDocument::DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                                       const std::atomic<bool>* abort) {
    out.Reset();
    Record image;
    bool jpeg;
    if (!OpenImage(href, image, jpeg, abort)) {
        return false;
    }
    auto* context = const_cast<std::atomic<bool>*>(abort);
    if (!jpeg) {
        return DecodePngStreamToL8({&image, Record::Consume}, max_w, max_h, out, ReaderImageCancelled, context);
    }
    Record input = image;
    if (DecodeJpegStreamToL8({&input, Record::Consume}, max_w, max_h, out, ReaderImageCancelled, context)) {
        return true;
    }
    if (ReaderImageCancelled(context)) {
        return false;
    }
    ImageDecodeError error;
    if (DecodeProgressiveJpegFile(fp_, image.size, max_w, max_h, out, ReaderImageCancelled,
                                  context, &error, nullptr, image.start)) {
        return true;
    }
    // 部分普通 JPEG 不被 ROM 解码器支持，复用 EPUB 的软件解码回退。
    return error == ImageDecodeError::kInvalidData &&
           DecodeBufferedImageToL8({&image, Record::Consume}, image.size, max_w, max_h, out, ReaderImageCancelled, context);
}
