#pragma once
#include <cstdint>
#include <string>
#include <vector>

// TXT 的章节和内容块为零，偏移为源文件字节；章节书记录原章节、正文块及块内 UTF-8 偏移，独立于分页。
struct BookSourcePosition {
    uint32_t chapter = 0, block = 0, offset = 0;
};

/** @brief 按章节、内容块和块内偏移比较两个稳定源位置的先后 */
inline bool SourceBefore(const BookSourcePosition& a, const BookSourcePosition& b) {
    if (a.chapter != b.chapter) {
        return a.chapter < b.chapter;
    }
    if (a.block != b.block) {
        return a.block < b.block;
    }
    return a.offset < b.offset;
}

/** @brief 判断源位置是否位于包含起点、不包含终点的页面区间 */
inline bool SourceInPage(const BookSourcePosition& point, const BookSourcePosition& first,
                         const BookSourcePosition& end) {
    return !SourceBefore(point, first) && SourceBefore(point, end);
}

/** @brief 源区间，半开 [start, end)；P2 选区与画线共用 */
struct BookSourceRange {
    BookSourcePosition start, end;
};

/** @brief 判断两个源区间是否相交（空区间不相交） */
inline bool SourceRangesOverlap(const BookSourceRange& a, const BookSourceRange& b) {
    return SourceBefore(a.start, a.end) && SourceBefore(b.start, b.end) && SourceBefore(a.start, b.end) &&
           SourceBefore(b.start, a.end);
}

/** @brief 判断两个源位置是否相同（章节／内容块／块内偏移皆等） */
inline bool SourceEqual(const BookSourcePosition& a, const BookSourcePosition& b) {
    return !SourceBefore(a, b) && !SourceBefore(b, a);
}

/** @brief 书签／画线／备注：备注即画线＋note（P3 写 note 时沿用画线锚点） */
enum class BookBookmarkType : uint8_t {
    kBookmark = 0,
    kHighlight = 1,
    kNote = 2,
};

/** @brief 备注来源：0 手写，1 AI 答案存成备注 */
enum class BookNoteSource : uint8_t {
    kManual = 0,
    kAi = 1,
};

struct BookBookmark {
    uint32_t id = 0;
    BookSourcePosition start, end;
    uint32_t page = 0;
    int64_t added_at = 0;
    std::string excerpt;
    BookBookmarkType type = BookBookmarkType::kBookmark;
    uint8_t style = 0;  // 画线样式：v2 只有底线（0）
    std::string note;   // 备注文字；AI 答案存成备注时 source = kAi
    BookNoteSource note_source = BookNoteSource::kManual;
    std::string person_id;  // 写入时当下的选人；v2 只记录、不分人不过滤
};

/**
 * @brief 在画线／备注中找命中 source 的第一则（id 降冪＝最新優先）。
 *
 * 半开 [start, end)：命中起点算命中、命中终点不算；只看指定页的
 * kHighlight／kNote（普通书签不参与正文命中）。长按与点按共用同一语意，
 * 命中既有项目时开其编辑器，不建新选区。
 */
inline const BookBookmark* FindBookmarkAtSource(const std::vector<BookBookmark>& entries,
                                                const BookSourcePosition& source, int page) {
    for (const auto& entry : entries) {
        if ((entry.type == BookBookmarkType::kHighlight || entry.type == BookBookmarkType::kNote) &&
            static_cast<int>(entry.page) == page && !SourceBefore(source, entry.start) &&
            SourceBefore(source, entry.end)) {
            return &entry;
        }
    }
    return nullptr;
}

/**
 * @brief 在画线／备注中找与 range 相同（exact_only）或相交的第一则（id 降冪＝最新優先）。
 *
 * 纵深防御用：画线／加备注送出前再查一次，完全相同范围改走 Update、
 * 部分重叠改开既有项目编辑，不静默新建重叠纪录（合併语意未定案，不合併）。
 */
inline const BookBookmark* FindBookmarkForRange(const std::vector<BookBookmark>& entries,
                                                const BookSourceRange& range, bool exact_only) {
    for (const auto& entry : entries) {
        if (entry.type != BookBookmarkType::kHighlight && entry.type != BookBookmarkType::kNote) {
            continue;
        }
        if (exact_only ? (SourceEqual(range.start, entry.start) && SourceEqual(range.end, entry.end))
                       : SourceRangesOverlap(range, BookSourceRange{entry.start, entry.end})) {
            return &entry;
        }
    }
    return nullptr;
}

class BookBookmarkStore {
public:
    static constexpr size_t kMaxBookmarks = 256, kMaxExcerptBytes = 768;
    static constexpr size_t kMaxNoteBytes = 768, kMaxPersonIdBytes = 64;
    // 每则：40（编号＋起迄＋页码＋时间）＋4＋768（摘录）＋4＋768（备注）＋4（类型／样式／来源／人名长度）＋64（人名）
    static constexpr size_t kMaxEntryBytes = 1652;
    static constexpr size_t kMaxFileBytes = 36 + kMaxBookmarks * kMaxEntryBytes;
    static constexpr uint32_t kFileVersion = 2;

    /** @brief 加载与书籍文件信息匹配的书签，允许恢复完整临时记录，失败原因由 Error 提供 */
    void Load(const std::string& book_path, uint64_t file_size, int64_t mtime, uint32_t format);

    /** @brief 借用按编号从新到旧排列的书签列表，顺序不依赖系统时钟是否已校准 */
    const std::vector<BookBookmark>& Entries() const {
        return entries_;
    }

    /** @brief 借用加载阶段的错误信息，非空时禁止覆盖原书签记录 */
    const std::string& Error() const {
        return error_;
    }

    /** @brief 分配书签编号并保存新记录，失败保留原列表并写出原因 */
    bool Add(BookBookmark entry, std::string& error);

    /** @brief 按编号更新一则记录（P3 备註改／删用；v2 已实作） */
    bool Update(uint32_t id, BookBookmark entry, std::string& error);

    /** @brief 按编号删除书签并保存，失败保留原列表并写出原因 */
    bool Remove(const std::vector<uint32_t>& ids, std::string& error);

private:
    bool Save(const std::vector<BookBookmark>& entries, std::string& error);
    std::string path_, error_;
    uint64_t file_size_ = 0;
    int64_t mtime_ = 0;
    uint32_t format_ = 0;
    std::vector<BookBookmark> entries_;
};
