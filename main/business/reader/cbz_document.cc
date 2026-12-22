#include "cbz_document.h"

#include <esp_log.h>
#include "book_library.h"
#include "zip_image_decode.h"

static constexpr const char* TAG = "CbzDoc";
static constexpr size_t kMaxManifestBytes = 64 * 1024;

bool CbzDocument::Open(const char* path) {
    Close();
    if (path == nullptr || !zip_.Open(path)) {
        error_ = zip_.Error();
        return false;
    }
    path_ = path;
    title_ = TitleFromPath(path);
    std::vector<std::string> entries;
    if (!zip_.ListEntries(entries)) {
        error_ = BookReadError::kInvalidData;
        Close();
        return false;
    }
    for (const auto& name : entries) {
        if (cbz_pages::IsManifestEntry(name)) {
            std::vector<uint8_t> bytes;
            if (zip_.ReadEntry(name.c_str(), bytes, kMaxManifestBytes)) {
                manifest_ = cbz_pages::ParseManifest(
                    std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            }
            break;
        }
    }
    pages_ = cbz_pages::SelectPages(std::move(entries));
    if (pages_.empty()) {
        ESP_LOGW(TAG, "cbz has no page images");
        error_ = BookReadError::kInvalidData;
        Close();
        return false;
    }
    error_ = BookReadError::kNone;
    ESP_LOGI(TAG, "cbz open pages=%u rtl=%d chapters=%u",
             static_cast<unsigned>(pages_.size()), ManifestRightToLeft() ? 1 : 0,
             static_cast<unsigned>(manifest_.chapters.size()));
    return true;
}

void CbzDocument::Close() {
    zip_.Close();
    path_.clear();
    title_.clear();
    pages_.clear();
    manifest_ = cbz_pages::Manifest{};
}

bool CbzDocument::StreamChapterBlocks(int page_index, const ContentBlockSink& sink) {
    if (page_index < 0 || page_index >= PageCount()) {
        error_ = BookReadError::kInvalidData;
        return false;
    }
    ContentBlock block;
    block.kind = ContentKind::kImage;
    block.image_href = pages_[static_cast<size_t>(page_index)];
    return sink(std::move(block));
}

bool CbzDocument::DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                                      const std::atomic<bool>* abort, ImageDecodeError* error) {
    return DecodeZipEntryImageToL8(zip_, href, max_w, max_h, out, abort, error);
}

bool CbzDocument::DecodeCoverImageToL8(int max_w, int max_h, RasterImage& out,
                                       const std::atomic<bool>* abort) {
    if (pages_.empty()) {
        return false;
    }
    return DecodeItemImageToL8(pages_.front().c_str(), max_w, max_h, out, abort);
}

bool CbzDocument::LoadEntryBytes(const char* href, std::vector<uint8_t>& out, size_t max_bytes) {
    out.clear();
    if (href == nullptr || href[0] == '\0') {
        return false;
    }
    return zip_.ReadEntry(href, out, max_bytes);
}

bool CbzDocument::GetEntrySize(const char* href, size_t* size) {
    if (href == nullptr || href[0] == '\0' || size == nullptr) {
        return false;
    }
    return zip_.GetUncompressedSize(href, size);
}
