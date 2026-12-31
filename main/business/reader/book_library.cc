#include <atomic>
#include <cstring>
#include "book_library.h"
#include "boards/common/storage/sd_access.h"
#include "epub_document.h"
#include "fb2_document.h"
#include "list_thumbnail_cache.h"
#include "mobi_document.h"

static std::atomic<uint32_t> s_revision{0};

void InvalidateBookLibraryCache() {
    ++s_revision;
    ClearListThumbnailCache();
}

uint32_t BookLibraryRevision() {
    return s_revision.load() + SdAccessMountGeneration();
}

std::string TitleFromPath(const char* path) {
    if (path == nullptr) {
        return {};
    }
    const char* base = std::strrchr(path, '/');
    base = base ? base + 1 : path;
    std::string title = base;
    const size_t dot = title.find_last_of('.');
    if (dot != std::string::npos) {
        title = title.substr(0, dot);
    }
    return title;
}

std::unique_ptr<ChapterDocument> OpenChapterDocument(BookFormat format, const char* path, bool load_toc,
                                                     BookReadError* error, const std::function<bool()>& interrupted) {
    std::unique_ptr<ChapterDocument> doc;
    bool opened = false;
    if (format == BookFormat::kFb2) {
        auto fb2 = std::make_unique<Fb2Document>();
        opened = fb2->Open(path, load_toc, interrupted);
        doc = std::move(fb2);
    } else {
        std::unique_ptr<HtmlDocument> html;
        if (format == BookFormat::kMobi) {
            html = std::make_unique<MobiDocument>();
        } else if (format == BookFormat::kEpub) {
            html = std::make_unique<EpubDocument>();
        } else {
            if (error) {
                *error = BookReadError::kUnsupported;
            }
            return nullptr;
        }
        opened = html->Open(path, load_toc);
        doc = std::move(html);
    }
    if (!opened) {
        if (error) {
            *error = doc->Error();
        }
        return nullptr;
    }
    return doc;
}
