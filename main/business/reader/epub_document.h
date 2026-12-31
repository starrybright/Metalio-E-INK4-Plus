#pragma once

#include <atomic>
#include <string>
#include <vector>
#include "html_document.h"
#include "infra/image/image_decode_error.h"
#include "zip_reader.h"

// EPUB 2/3 元数据 + spine + 封面/章节抽取（借鉴 CrossPoint 流程，POSIX/ZIP 实现）。
class EpubDocument final : public HtmlDocument {
public:
    /** @brief 创建尚未打开归档的 EPUB 文档 */
    EpubDocument() = default;

    /** @brief 打开 EPUB；仅提取封面时可跳过章节目录解析 */
    bool Open(const char* path, bool load_toc = true) override;

    /** @brief 关闭归档并清空元数据、阅读顺序和导航目录 */
    void Close();

    /** @brief 卸卡前关闭条目流和归档句柄，保留元数据与目录 */
    void DetachSd() override {
        zip_.DetachFile();
    }

    /** @brief 重新打开已加载归档的文件句柄，失败返回 false */
    bool ReattachSd() override {
        return zip_.ReattachFile();
    }

    /** @brief 获取阅读顺序中的条目数，独立于原生导航目录项数 */
    int SpineCount() const override {
        return static_cast<int>(spine_.size());
    }

    /** @brief 有界检查所有阅读顺序条目是否均为单图页面，正文文字或复杂页面返回 false */
    bool DetectPageImages() override;

    /**
     * @brief 流式解码条目图片到 L8（JPEG/PNG；PSRAM 工作区，不整包装入）
     * @param abort 非空且为 true 时尽快中止
     */
    bool DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                             const std::atomic<bool>* abort = nullptr) override {
        return DecodeItemImageToL8(href, max_w, max_h, out, abort, nullptr);
    }

    /** @brief 同上，另回報失敗分類（頁圖路徑決定重試與提示文案） */
    bool DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                             const std::atomic<bool>* abort, ImageDecodeError* error);

    /** @brief 整頁問 AI：讀條目原始 bytes（不解碼）；max_bytes 為讀入上限 */
    bool LoadItemBytes(const char* href, std::vector<uint8_t>& out, size_t max_bytes);

    /** @brief 讀條目宣告解壓大小（整頁問 AI 讀前擋超大條目） */
    bool GetItemUncompressedSize(const char* href, size_t* size);

private:
    /** @brief 解压阅读顺序指定的 ZIP 条目并提供章节相对路径 */
    bool ReadChapter(int index, HtmlBlockParser& parser, const std::atomic<bool>* cancelled) override;

    bool ParseContainer(bool load_toc);
    bool ParseOpf(const std::string& opf_path, bool load_toc);
    bool ParseNavigation(const std::string& href, bool ncx);
    static std::string DirOf(const std::string& path);

    ZipReader zip_;
    std::vector<std::string> spine_;  // 阅读顺序中的归档路径
};
