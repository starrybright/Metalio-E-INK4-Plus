#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "html_document.h"

// MOBI / AZW / AZW3 / PRC：PalmDOC 容器 + MOBI6 或 KF8 正文，复用 EPUB 的 HTML 流解析。
class MobiDocument final : public HtmlDocument {
public:
    /** @brief 创建尚未打开文件的 MOBI 文档 */
    MobiDocument();

    /** @brief 关闭文件并释放索引、解压表和章节缓存 */
    ~MobiDocument() override;

    MobiDocument(const MobiDocument&) = delete;
    MobiDocument& operator=(const MobiDocument&) = delete;

    /** @brief 打开 MOBI 家族文件；仅提取封面时可跳过目录解析 */
    bool Open(const char* path, bool load_toc = true) override;

    /** @brief 关闭文件并清空元数据、章节和目录 */
    void Close();

    /** @brief 卸卡前关闭文件句柄，保留重新打开所需的路径与索引 */
    void DetachSd() override;

    /** @brief 按保留路径恢复文件句柄，已经打开时直接返回成功 */
    bool ReattachSd() override;

    /** @brief 获取阅读顺序中的章节数 */
    int SpineCount() const override {
        return static_cast<int>(chapters_.size());
    }

    /** @brief 复用 HTML 单图页面判定，缓存命中时直接返回结果 */
    bool DetectPageImages() override {
        return page_images_;
    }

    /** @brief 探测书内插图尺寸，失败时由排版器保留默认占位 */
    bool ImageDimensions(const char* href, int* width, int* height, const std::atomic<bool>* cancelled);

    /** @brief 解码条目图片到 L8 */
    bool DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                             const std::atomic<bool>* abort = nullptr) override;

private:
    friend class BookSession; // 结构缓存直接读写原始章节索引，缓存校验通过后才发布文档

    struct Chapter {
        uint32_t record = 0; // 起始正文记录，相对书头从 1 计数
        uint32_t offset = 0; // 记录解压后的章首字节偏移
        uint32_t length = 0; // 转码前的章节字节数
    };

    struct ChapterScanner;
    struct Record;
    struct HuffDict;
    struct TextStream;
    using TextSink = std::function<bool(std::string_view bytes, uint32_t record, uint32_t offset, bool last)>;

    /** @brief 按记录偏移解压章节，处理跨块转码并提供 KF8 图片映射 */
    bool ReadChapter(int index, HtmlBlockParser& parser, const std::atomic<bool>* cancelled) override;

    bool OpenHeader(const char* path);
    bool OpenRecord(uint32_t index, Record& out);
    bool OpenImage(const char* href, Record& image, bool& jpeg, const std::atomic<bool>* abort);
    bool ParseHeader(uint32_t record);
    bool LoadHuff();
    bool StreamText(int chapter, const TextSink& sink, const std::atomic<bool>* cancelled = nullptr);
    bool PrepareText();
    bool IndexBody();
    std::string DecodeText(std::string in) const;

    FILE* fp_ = nullptr;
    uint32_t file_size_ = 0;
    std::vector<uint32_t> records_;
    uint32_t header_record_ = 0;
    uint16_t compression_ = 0;
    uint16_t text_records_ = 0;
    uint32_t text_length_ = 0;
    uint32_t encoding_ = 65001;
    uint32_t first_image_ = 0xFFFFFFFFu;
    uint32_t huff_record_ = 0xFFFFFFFFu;
    uint32_t huff_count_ = 0;
    uint32_t extra_flags_ = 0;
    uint32_t fdst_record_ = 0xFFFFFFFFu;
    uint32_t kf8_boundary_ = 0xFFFFFFFFu;
    bool kf8_ = false;
    bool page_images_ = false;
    std::unique_ptr<HuffDict> huff_;
    std::unique_ptr<TextStream> resume_; // 顺序读章时沿用同一条记录的解压窗口
    HtmlFlowImages flow_images_; // KF8 flow 编号对应的图片资源编号
    std::vector<Chapter> chapters_;
};
