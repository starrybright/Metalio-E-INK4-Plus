#pragma once

#include <atomic>
#include <string>
#include <vector>
#include "cbz_pages.h"
#include "infra/image/image_decode_error.h"
#include "reader_types.h"
#include "zip_reader.h"

// CBZ (zip of page images) document. One page = one chapter with a single
// kImage block, feeding the existing page-images pipeline.
class CbzDocument {
public:
    bool Open(const char* path);
    void Close();
    bool IsOpen() const {
        return zip_.IsOpen();
    }
    void DetachSd() {
        zip_.DetachFile();
    }
    bool ReattachSd() {
        return zip_.ReattachFile();
    }
    const std::string& Path() const {
        return path_;
    }
    const std::string& Title() const {
        return title_;
    }
    int PageCount() const {
        return static_cast<int>(pages_.size());
    }
    // manifest.json direction; false when absent (default left-to-right).
    bool ManifestRightToLeft() const {
        return manifest_.has_direction && manifest_.right_to_left;
    }
    // manifest metadata/chapters (server pack v3); empty for plain CBZ.
    const cbz_pages::Metadata& Metadata() const {
        return manifest_.metadata;
    }
    const std::vector<cbz_pages::Chapter>& Chapters() const {
        return manifest_.chapters;
    }
    // Emits exactly one kImage block (href = entry name). Never decodes:
    // structure scan and neighbor prefetch call this for every page.
    bool StreamChapterBlocks(int page_index, const ContentBlockSink& sink);
    bool DecodeItemImageToL8(const char* href, int max_w, int max_h, RasterImage& out,
                             const std::atomic<bool>* abort = nullptr, ImageDecodeError* error = nullptr);
    // 整頁問 AI：讀當前頁條目原始 bytes（不解碼）；max_bytes 為讀入上限。
    bool LoadEntryBytes(const char* href, std::vector<uint8_t>& out, size_t max_bytes);
    bool GetEntrySize(const char* href, size_t* size);
    bool DecodeCoverImageToL8(int max_w, int max_h, RasterImage& out,
                              const std::atomic<bool>* abort = nullptr);
    BookReadError Error() const {
        return error_;
    }

private:
    BookReadError error_ = BookReadError::kInvalidData;
    ZipReader zip_;
    std::string path_;
    std::string title_;
    std::vector<std::string> pages_;
    cbz_pages::Manifest manifest_;
};
