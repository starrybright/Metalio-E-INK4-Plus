#pragma once

#include "html_document.h"

class Fb2Document final : public ChapterDocument {
public:
    /** @brief 扫描 FB2 元数据、正文范围和图片索引，不缓存整本书 */
    bool Open(const char* path, bool load_toc = true,
              const std::function<bool()>& interrupted = {});

    /** @brief 清空文档与索引 */
    void Close();

    /** @brief 暂停读取，文档不持有长期文件句柄 */
    void DetachSd() override;

    /** @brief 核对源文件身份后恢复读取 */
    bool ReattachSd() override;

    /** @brief 获取非重叠正文范围数量 */
    int SpineCount() const override { return static_cast<int>(chapters_.size()); }

    /** @brief 从指定正文范围流式输出 UTF-8 段落与图片 */
    bool StreamChapterBlocks(int chapter, const ContentBlockSink& sink, const HtmlAnchorSink& anchors = {},
                             const std::atomic<bool>* cancelled = nullptr) override;

    /** @brief FB2 采用文字与插图排版 */
    bool DetectPageImages() override { return false; }

    /** @brief 流式解码内嵌 Base64 图片 */
    bool DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                             const std::atomic<bool>* cancelled = nullptr) override;

private:
    struct ImageStream;
    std::unique_ptr<ImageStream> OpenImage(const char* href, const std::atomic<bool>* cancelled);

    struct ChapterRange {
        uint32_t begin = 0, end = 0; // 源文件字节半开范围
    };
    struct BinaryRange {
        std::string id; // 书内图片标识
        uint32_t begin = 0, end = 0; // Base64 源字节范围
    };
    std::vector<ChapterRange> chapters_;
    std::vector<BinaryRange> binaries_;
    uint64_t file_size_ = 0;
    int64_t mtime_ = 0;
    int encoding_ = 0; // UTF-8、UTF-16LE、UTF-16BE、Windows-1251
    bool detached_ = false;
};
