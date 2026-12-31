#pragma once

#include <algorithm>
#include <atomic>
#include <cctype>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "html_content.h"
#include "reader_types.h"

struct ChapterTocEntry {
    std::string title;     // 原生目录标题
    std::string fragment;  // 已解码的正文锚点，不含井号
    int spine_index = -1;  // 对应阅读顺序条目
    uint16_t depth = 0;    // 原生目录层级，顶层为零
};

// 章节式文档共享元数据和目录，各格式按源文件顺序提供正文块与图片。
class ChapterDocument {
public:
    virtual ~ChapterDocument() = default;

    /** @brief 卸卡前关闭文件句柄，保留目录和索引 */
    virtual void DetachSd() = 0;

    /** @brief 恢复已打开文档的文件句柄 */
    virtual bool ReattachSd() = 0;

    /** @brief 获取阅读顺序中的章节数 */
    virtual int SpineCount() const = 0;

    /** @brief 检查是否启用整页图片排版 */
    virtual bool DetectPageImages() = 0;

    /** @brief 分块解析指定章节，向排版器提交正文和锚点 */
    virtual bool StreamChapterBlocks(int index, const ContentBlockSink& sink, const HtmlAnchorSink& anchors = {},
                                     const std::atomic<bool>* cancelled = nullptr) = 0;

    /** @brief 将指定资源解码为 L8 灰度图，支持取消 */
    virtual bool DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                                     const std::atomic<bool>* abort = nullptr) = 0;

    /** @brief 借用书名，缺失元数据时使用文件名标题 */
    const std::string& Title() const {
        return title_;
    }

    /** @brief 借用作者信息 */
    const std::string& Author() const {
        return author_;
    }

    /** @brief 获取书籍语言，缺失时为空 */
    const std::string& Language() const {
        return language_;
    }

    /** @brief 借用封面资源路径，无封面时为空 */
    const std::string& CoverHref() const {
        return cover_href_;
    }

    /** @brief 获取原生导航目录，无原生目录时返回空列表 */
    const std::vector<ChapterTocEntry>& Toc() const {
        return toc_;
    }

    /** @brief 获取最近一次读取失败的原因 */
    BookReadError Error() const {
        return error_;
    }

    /** @brief 通过文档的图片解码入口加载封面 */
    bool DecodeCoverImageToL8(int max_w, int max_h, RasterImage& out, const std::atomic<bool>* abort = nullptr) {
        return DecodeItemImageToL8(cover_href_.c_str(), max_w, max_h, out, abort);
    }

protected:
    void ClearMetadata() {
        path_.clear();
        title_.clear();
        author_.clear();
        language_.clear();
        cover_href_.clear();
        toc_.clear();
    }

    BookReadError error_ = BookReadError::kInvalidData;
    std::string path_;
    std::string title_;
    std::string author_;
    std::string language_;
    std::string cover_href_;
    std::vector<ChapterTocEntry> toc_;
};

// EPUB 与 MOBI 共用 HTML 解析，FB2 直接将 XML 内容转换为正文块。
class HtmlDocument : public ChapterDocument {
public:
    /** @brief 打开文档，仅读取封面或作者时可跳过正文和目录 */
    virtual bool Open(const char* path, bool load_toc = true) = 0;

    /** @brief 流式解析 HTML 正文及目录锚点 */
    bool StreamChapterBlocks(int index, const ContentBlockSink& sink, const HtmlAnchorSink& anchors = {},
                             const std::atomic<bool>* cancelled = nullptr) override;

protected:
    /** @brief 按容器格式定位章节，分块向解析器提供 UTF-8 正文 */
    virtual bool ReadChapter(int index, HtmlBlockParser& parser, const std::atomic<bool>* cancelled) = 0;

    bool ContinueReading(const std::atomic<bool>* cancelled, size_t& bytes, size_t interval);

    /** @brief 仅含一张图片且没有可见文字的章节可按整页图片排版 */
    bool IsSingleImagePage(int index, std::string_view markup = {}, const HtmlFlowImages* flows = nullptr) {
        int images = 0;
        const ContentBlockSink check = [&](ContentBlock&& block) {
            if (block.kind == ContentKind::kImage) {
                return ++images == 1;
            }
            return std::all_of(block.text.begin(), block.text.end(), [](unsigned char c) { return std::isspace(c); });
        };
        if (markup.empty()) {
            return StreamChapterBlocks(index, check) && images == 1;
        }
        const HtmlAnchorSink anchors;
        HtmlBlockParser parser(check, anchors);
        parser.flow_images = flows;
        return parser.Feed(reinterpret_cast<const uint8_t*>(markup.data()), markup.size()) && parser.Finish() && images == 1;
    }
};

/** @brief 打开章节式文档，失败时返回空指针。FB2 扫描期间可通过回调中断。 */
std::unique_ptr<ChapterDocument> OpenChapterDocument(BookFormat format, const char* path, bool load_toc,
                                                     BookReadError* error = nullptr,
                                                     const std::function<bool()>& interrupted = {});
