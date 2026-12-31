#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "reader_types.h"

struct HtmlFlowImage {
    uint32_t flow;  // KF8 附属分段编号
    uint32_t image; // 该分段按引用顺序出现的图片编号
};

using HtmlFlowImages = std::vector<HtmlFlowImage>;
using HtmlAnchorSink =
    std::function<void(const std::string&, uint32_t, uint32_t)>;  // 锚点名称、正文块序号及块内字节偏移

// HTML 与 FB2 各自解析标签，共用分块、跨块分词和正文位置计数。
class ChapterBlockWriter {
protected:
    friend class Fb2Document;
    ChapterBlockWriter(const ContentBlockSink& sink, size_t limit) : sink_(sink), limit_(limit) {}

    bool Emit(bool more);
    bool EmitImage(std::string href, int width = 0, int height = 0);
    bool Append(char c);
    bool Text(char c);

    const ContentBlockSink& sink_;
    const size_t limit_; // 分块阈值，保留完整 UTF-8 字符
    uint32_t source_block_ = 0, source_offset_ = 0;
    std::string text_;
    bool in_heading_ = false;
    bool continuation_ = false; // 当前段是否已输出过前序片段
    bool last_space_ = true;    // 跨输出片段保留空白合并状态
};

/** @brief 有界 HTML 流解析器，跨读取块保留标签、实体及段落状态。 */
class HtmlBlockParser : private ChapterBlockWriter {
public:
    std::string base_dir;                        // EPUB 章节相对路径基准
    const HtmlFlowImages* flow_images = nullptr; // 借用 KF8 附属分段的图片映射

    /** @brief 追加 HTML 数据块并同步输出正文，失败或消费者停止时返回 false。 */
    bool Feed(const uint8_t* data, size_t size);

private:
    friend class HtmlDocument; // 解析器与借用的回调仅在同步读章期间有效
    HtmlBlockParser(const ContentBlockSink& sink, const HtmlAnchorSink& anchors)
        : ChapterBlockWriter(sink, 8192), anchors_(anchors) {}

    bool Finish();
    bool Tag();
    void Anchor(const char* begin, const char* end);
    const HtmlAnchorSink& anchors_; // 可选锚点观察者，不改变正文分块
    std::string tag_, entity_;
    bool in_tag_ = false, in_head_ = false, in_script_ = false, in_style_ = false, comment_ = false;
    char quote_ = 0;
};

/** @brief 解码常用 HTML 实体及 Unicode 数字引用。 */
std::string DecodeHtmlEntities(const std::string& in);

/** @brief 解码 EPUB 链接中的百分号编码，格式无效时返回空串。 */
std::string DecodeUrlComponent(const std::string& in);

/** @brief 解析 ZIP 内相对路径、根路径和百分号编码，拒绝外部链接及越过根目录的路径。 */
std::string NormalizeZipPath(const std::string& base_dir, const std::string& href);

/** @brief 追加一位 Kindle Base32 数字，遇到分隔符时返回 false，溢出时保留无效编号 */
bool AppendKindleDigit(uint32_t& value, unsigned char c);

/** @brief 将 MOBI 资源编号转换为阅读器内部图片路径 */
std::string MobiImageHref(uint32_t index);
