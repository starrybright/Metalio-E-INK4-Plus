
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <dirent.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <freetype/ftsnames.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>
#include <lvgl.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ui/apps/book/settings/book_font_multi.h"
#include "assets/lang_config.h"
#include "boards/common/storage/sd_access.h"
#include "boards/common/storage/sd_directory_page.h"
#include "infra/storage/sd_paths.h"
#include "sysmgmt/power/policy/power_policy.h"
#include "ui/common/drawing/adapter/epd_refresh.h"
#include "ui/common/drawing/adapter/lv_adapter_display.h"
#include "ui/common/drawing/font/epdfont.h"
#include "ui/common/drawing/font/ttf_face.h"
#include "ui/apps/book/book_font_runtime.h"
#include "ui/common/drawing/font/font_display_name.h"
#include "ui/common/drawing/font/font_list_cache.h"
#include "ui/apps/book/book_geom.h"
#include "ui/apps/book/book_nav.h"
#include "ui/apps/book/book_screen_priv.h"
#include "ui/apps/book/reader/book_layout_debounce.h"
#include "ui/apps/book/reader/book_reader_body.h"
#include "ui/apps/book/reader/book_reader_overlay.h"
#include "business/reader/book_reader_prefs.h"
#include "ui/apps/book/settings/book_settings_sheet.h"
#include "ui/apps/book/settings/book_ttf_panel.h"
#include "ui/common/widgets/screen_common.h"

bool ReadFontEntryLess(const ReadFontEntry& a, const ReadFontEntry& b) {
    if (a.size_px != b.size_px) {
        return a.size_px < b.size_px;
    }
    return a.file < b.file;
}

static SdDirectoryPage s_font_directory;
static lv_timer_t* s_font_scan_timer = nullptr;

static bool FontDirectoryFilter(const char* path, bool directory) {
    const bool source = std::strncmp(path, SD_PATH_FONT_SRC "/", std::strlen(SD_PATH_FONT_SRC) + 1) == 0;
    const char* relative = path + std::strlen(source ? SD_PATH_FONT_SRC : SD_PATH_FONTS) + 1;
    if (directory || !SdIsValidFileName(relative)) {
        return false;
    }
    // 原廠備用長名不再於過濾層隱藏：89.25 分組時併入 misans 字族並去重。
    const char* extension = std::strrchr(relative, '.');
    return source ? IsTtfFileName(relative) : extension && !strcasecmp(extension, ".ef");
}

// ---------- 字型清單中繼資料持久快取（89.27） ----------
// 向量顯示名與 EF line_height 以檔名＋大小＋mtime 為鍵存於 SD 快取檔，
// 跨開機命中免重掃；目錄頁快取離開設定即清、名稱 RAM 快取開機即失，
// 持久快取使冷開清單只剩目錄列舉與 stat。快取損壞自動以可用部分重建。
static constexpr const char* kFontListCachePath = SD_PATH_FONTS "/.fontlist-cache";
static constexpr const char* kFontListCacheTmpPath = SD_PATH_FONTS "/.fontlist-cache.tmp";
static std::mutex s_font_list_cache_mutex;
static bool s_font_list_cache_loaded = false;
static bool s_font_list_cache_dirty = false;
static std::vector<FontListCacheEntry> s_font_list_cache;
static std::vector<std::string> s_font_list_seen;
static std::atomic<int> s_font_cache_hits{0};
static std::atomic<int> s_font_cache_misses{0};
static std::atomic<int64_t> s_font_extract_us{0};

static void LoadFontListCacheLocked() {
    if (s_font_list_cache_loaded) {
        return;
    }
    s_font_list_cache_loaded = true;
    FILE* fp = std::fopen(kFontListCachePath, "rb");
    if (!fp) {
        return;
    }
    std::string text;
    char buffer[2048];
    size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), fp)) > 0) {
        text.append(buffer, got);
        if (text.size() > 256 * 1024) {
            break;
        }
    }
    std::fclose(fp);
    s_font_list_cache = ParseFontListCache(text);
    ESP_LOGI(TAG, "font list cache loaded entries=%u", static_cast<unsigned>(s_font_list_cache.size()));
}

static void PersistFontListCacheIfDirty() {
    std::string text;
    {
        std::lock_guard<std::mutex> lock(s_font_list_cache_mutex);
        if (!s_font_list_cache_dirty) {
            return;
        }
        FontListCachePrune(&s_font_list_cache, s_font_list_seen);
        text = SerializeFontListCache(s_font_list_cache);
        s_font_list_cache_dirty = false;
    }
    SdAccessTransaction transaction;
    if (!transaction) {
        return;
    }
    FILE* fp = std::fopen(kFontListCacheTmpPath, "wb");
    if (!fp) {
        ESP_LOGW(TAG, "font list cache write unavailable");
        return;
    }
    const bool written = text.empty() || std::fwrite(text.data(), 1, text.size(), fp) == text.size();
    std::fclose(fp);
    if (!written) {
        ESP_LOGW(TAG, "font list cache write failed");
        return;
    }
    unlink(kFontListCachePath);
    if (rename(kFontListCacheTmpPath, kFontListCachePath) != 0) {
        ESP_LOGW(TAG, "font list cache rename failed errno=%d", errno);
        return;
    }
    ESP_LOGI(TAG, "font list cache saved bytes=%u", static_cast<unsigned>(text.size()));
}

// 手工解析 SFNT name table（89.27）：單一 FILE* 讀 offset table 與 name
// table 兩段即可挑名，取代 transient FreeType stream 逐讀 fopen 的慢路徑。
// 解析不出可用名稱時回空字串，呼叫端再走 FreeType 回退（行為不變）。
static std::string ExtractLocalizedFamilyNameManual(const std::string& path) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        return std::string();
    }
    std::string picked;
    std::vector<uint8_t> header(16);
    size_t header_read = std::fread(header.data(), 1, header.size(), fp);
    if (header_read >= 12) {
        size_t base = 0;
        if (header[0] == 't' && header[1] == 't' && header[2] == 'c' && header[3] == 'f' && header_read >= 16) {
            base = SfntReadU32(header.data() + 12);
        }
        if (base + 12 <= 64 * 1024) {
            const size_t want = base + 12 + 16 * 256;
            header.resize(want);
            if (std::fseek(fp, 0, SEEK_SET) == 0) {
                header_read = std::fread(header.data(), 1, want, fp);
            }
        }
    }
    uint32_t name_offset = 0;
    uint32_t name_length = 0;
    if (header_read >= 12 && SfntFindNameTable(header.data(), header_read, &name_offset, &name_length) &&
        name_length <= 512 * 1024) {
        std::vector<uint8_t> table(name_length);
        if (std::fseek(fp, static_cast<long>(name_offset), SEEK_SET) == 0 &&
            std::fread(table.data(), 1, table.size(), fp) == table.size()) {
            std::vector<SfntNameRecord> records;
            if (SfntParseNameTable(table.data(), table.size(), &records)) {
                picked = PickLocalizedFamilyName(records, "");
            }
        }
    }
    std::fclose(fp);
    return picked;
}

// 向量字型在地化家族名（89.23）：挑選邏輯見 font_display_name.h。
// 89.27 改先手工解析 name table（快），解析不出名稱才走 FreeType 回退。
// 讀取失敗回空字串（呼叫端回退檔名），不影響清單載入。
// 結果依路徑＋mtime＋大小快取於 RAM，持久快取由 FontDirectoryMetadata 處理。
static std::string ExtractLocalizedFamilyNameForPath(const std::string& path, int64_t mtime, size_t bytes) {
    static std::map<std::string, std::string> cache;
    static std::mutex cache_mutex;
    const std::string key = path + "|" + std::to_string(mtime) + "|" + std::to_string(bytes);
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        const auto found = cache.find(key);
        if (found != cache.end()) {
            return found->second;
        }
    }
    const int64_t started_us = esp_timer_get_time();
    std::string picked = ExtractLocalizedFamilyNameManual(path);
    const char* via = "manual";
    if (picked.empty()) {
        via = "freetype";
        FT_Library library = nullptr;
        if (FT_Init_FreeType(&library) == 0) {
            FT_Face face = nullptr;
            std::atomic<bool> io_failed{false};
            if (TtfOpenFace(library, path.c_str(), &face, &io_failed, nullptr, true) && face) {
                std::vector<SfntNameRecord> records;
                const FT_UInt count = FT_Get_Sfnt_Name_Count(face);
                for (FT_UInt i = 0; i < count; ++i) {
                    FT_SfntName name{};
                    if (FT_Get_Sfnt_Name(face, i, &name) != 0) {
                        continue;
                    }
                    SfntNameRecord record;
                    if (DecodeSfntNameRecord(name.platform_id, name.encoding_id, name.language_id, name.name_id,
                                             name.string, name.string_len, &record)) {
                        records.push_back(std::move(record));
                    }
                }
                picked = PickLocalizedFamilyName(records, face->family_name ? face->family_name : "");
                FT_Done_Face(face);
            }
            FT_Done_FreeType(library);
        }
    }
    const int64_t elapsed_us = esp_timer_get_time() - started_us;
    s_font_extract_us.fetch_add(elapsed_us);
    const char* base_name = std::strrchr(path.c_str(), '/');
    ESP_LOGI(TAG, "font name extract file=%s ms=%lld via=%s", base_name ? base_name + 1 : path.c_str(),
             static_cast<long long>(elapsed_us / 1000), via);
    if (picked.empty()) {
        ESP_LOGW(TAG, "vector font localized name unavailable, fallback to filename");
    }
    {
        std::lock_guard<std::mutex> lock(cache_mutex);
        if (cache.size() >= 64) {
            cache.clear();
        }
        cache[key] = picked;
    }
    return picked;
}

static void FontDirectoryMetadata(SdDirectoryPage::Entry& entry) {
    const char* name = std::strrchr(entry.path.c_str(), '/');
    const std::string file = name ? name + 1 : entry.path;
    const bool vector = IsTtfFileName(file.c_str());
    const char kind = vector ? 'V' : 'E';
    const bool cacheable = !entry.error;
    if (cacheable) {
        std::lock_guard<std::mutex> lock(s_font_list_cache_mutex);
        LoadFontListCacheLocked();
        s_font_list_seen.push_back(FontListCacheSeenKey(kind, file));
        const FontListCacheEntry* hit = FontListCacheFind(
            s_font_list_cache, kind, file, static_cast<int64_t>(entry.bytes), entry.mtime);
        if (hit) {
            s_font_cache_hits.fetch_add(1);
            if (vector) {
                entry.title = hit->value;
            } else {
                int64_t metric = 0;
                entry.metric = FontListCacheParseInt64(hit->value, &metric) && metric > 0
                                   ? static_cast<int>(metric)
                                   : 0;
            }
            return;
        }
        s_font_cache_misses.fetch_add(1);
    }
    if (vector) {
        entry.title = ExtractLocalizedFamilyNameForPath(entry.path, entry.mtime, entry.bytes);
        if (cacheable) {
            std::lock_guard<std::mutex> lock(s_font_list_cache_mutex);
            FontListCacheUpsert(&s_font_list_cache,
                                FontListCacheEntry{kind, file, static_cast<int64_t>(entry.bytes), entry.mtime,
                                                   entry.title});
            s_font_list_cache_dirty = true;
        }
        return;
    }
    const int64_t started_us = esp_timer_get_time();
    FILE* fp = std::fopen(entry.path.c_str(), "rb");
    epdfont_header_t header{};
    const bool valid = fp && std::fread(&header, 1, sizeof(header), fp) == sizeof(header) &&
                       !std::memcmp(header.magic, EPDFONT_MAGIC, 8) && header.version == EPDFONT_VERSION;
    if (fp) {
        std::fclose(fp);
    }
    s_font_extract_us.fetch_add(esp_timer_get_time() - started_us);
    entry.metric = valid ? header.line_height : 0;
    if (!valid) {
        ESP_LOGW(TAG, "font page header unavailable");
    }
    if (cacheable) {
        std::lock_guard<std::mutex> lock(s_font_list_cache_mutex);
        FontListCacheUpsert(&s_font_list_cache,
                            FontListCacheEntry{kind, file, static_cast<int64_t>(entry.bytes), entry.mtime,
                                               std::to_string(valid ? header.line_height : -1)});
        s_font_list_cache_dirty = true;
    }
}

// ---------- 字族分組清單（89.25） ----------
// 目錄掃描一次取回全部字型檔（上限 kFontScanCap），分組後在本地以
// kReadFontPageSize 分頁；font_entries 只放目前頁的顯示項。

static constexpr int kFontScanCap = 256;
static std::vector<ReadFontEntry> s_all_display_entries;
static bool s_locate_current = false;

static bool FontEntryContainsFile(const ReadFontEntry& entry, const char* file) {
    if (!file || !*file) {
        return false;
    }
    if (entry.file == file) {
        return true;
    }
    return std::find(entry.member_files.begin(), entry.member_files.end(), file) != entry.member_files.end();
}

bool FontEntryIsCurrent(const ReadFontEntry& entry) {
    return FontEntryContainsFile(entry, BookReaderPrefsFontFile());
}

static int GroupedFontPageCount() {
    const int count = static_cast<int>(s_all_display_entries.size());
    return std::max(1, (count + kReadFontPageSize - 1) / kReadFontPageSize);
}

static void SliceFontPage() {
    auto& st = Book_State();
    const int pages = GroupedFontPageCount();
    st.settings.font_list_page = std::clamp(st.settings.font_list_page, 0, pages - 1);
    const int begin = st.settings.font_list_page * kReadFontPageSize;
    const int end = std::min<int>(begin + kReadFontPageSize, static_cast<int>(s_all_display_entries.size()));
    st.settings.font_entries.clear();
    for (int i = begin; i < end; ++i) {
        st.settings.font_entries.push_back(s_all_display_entries[static_cast<size_t>(i)]);
    }
}

static void ReadFontScanTick(lv_timer_t*) {
    auto& st = Book_State();
    if (st.reader.standby_paused || !st.reader.read_scr ||
        st.reader.read_chrome != BookUiState::ReadChrome::kSettings || st.settings.reader_tab != 1 ||
        !st.settings.settings_sheet || SdAccessIsQuiescing()) {
        CancelReadFontScan();
        return;
    }
    if (st.ttf.ttf_mode != BookUiState::TtfMode::kNone) {
        return;
    }
    SdDirectoryPage::Result result;
    const bool received = s_font_directory.Poll(result);
    if (!received && st.settings.font_scan_loading && !st.settings.font_loading_shown &&
        esp_timer_get_time() - st.settings.font_requested_us >= 180000) {
        st.settings.font_loading_shown = true;
        RequestSettingsSheetPaint();
    }
    if (received) {
        ++st.settings.font_list_revision;
        // 一次取回全部字型檔，分組為顯示清單後本地分頁（89.25）。
        std::vector<std::string> files;
        std::vector<int> metrics;
        std::vector<std::string> titles;
        for (const auto& item : result.entries) {
            const char* root = item.path.compare(0, std::strlen(SD_PATH_FONT_SRC) + 1, SD_PATH_FONT_SRC "/") == 0
                                   ? SD_PATH_FONT_SRC
                                   : SD_PATH_FONTS;
            const std::string file = item.path.substr(std::strlen(root) + 1);
            if (!SdIsValidFileName(file.c_str())) {
                continue;
            }
            files.push_back(file);
            metrics.push_back(item.metric);
            titles.push_back(item.title);
        }
        if (result.more) {
            ESP_LOGW(TAG, "font scan truncated at cap");
        }
        const char* current_file = BookReaderPrefsFontFile();
        const int vector_size = BookReaderPrefsFontSize();
        const std::vector<FontDisplayItem> display = BuildFontDisplayList(
            files, current_file ? current_file : "", vector_size > 0 ? vector_size : 0);
        s_all_display_entries.clear();
        for (const FontDisplayItem& item : display) {
            ReadFontEntry entry;
            const int rep = item.representative_index;
            entry.file = files[static_cast<size_t>(rep)];
            entry.size_px = metrics[static_cast<size_t>(rep)];
            entry.display_name = titles[static_cast<size_t>(rep)];
            entry.ef_group = item.ef_group;
            entry.representative_size = item.representative_size;
            for (int member : item.member_indices) {
                entry.member_files.push_back(files[static_cast<size_t>(member)]);
            }
            s_all_display_entries.push_back(std::move(entry));
        }
        if (s_locate_current) {
            s_locate_current = false;
            for (int i = 0; i < static_cast<int>(s_all_display_entries.size()); ++i) {
                if (FontEntryContainsFile(s_all_display_entries[static_cast<size_t>(i)], current_file)) {
                    st.settings.font_list_page = i / kReadFontPageSize;
                    break;
                }
            }
        }
        SliceFontPage();
        st.settings.font_scan_loading = false;
        st.settings.font_scan_failed = !result.ok;
        st.settings.font_scan_error = result.error;
        if (result.ok) {
            PersistFontListCacheIfDirty();
        }
        ESP_LOGI(TAG, "font scan done ms=%lld entries=%u cache_hits=%d cache_misses=%d extract_ms=%lld",
                 static_cast<long long>((esp_timer_get_time() - st.settings.font_requested_us) / 1000),
                 static_cast<unsigned>(result.entries.size()), s_font_cache_hits.load(),
                 s_font_cache_misses.load(), static_cast<long long>(s_font_extract_us.load() / 1000));
        RequestSettingsSheetPaint();
        if (!result.ok) {
            lv_timer_del(s_font_scan_timer);
            s_font_scan_timer = nullptr;
            return;
        }
    }
    if (s_font_directory.Counted() && !st.settings.font_scan_loading) {
        RequestSettingsSheetPaint();
        lv_timer_del(s_font_scan_timer);
        s_font_scan_timer = nullptr;
    }
}

bool DeleteReadFontFile(const std::string& file, std::string& err_out) {
    err_out.clear();
    if (!SdIsValidFileName(file.c_str()) || file.size() < 4 ||
        (!IsTtfFileName(file.c_str()) && strcasecmp(file.c_str() + file.size() - 3, ".ef") != 0)) {
        err_out = LangString_BOOK_FONT_NAME_INVALID;
        return false;
    }
    SdAccessTransaction transaction;
    if (!transaction) {
        err_out = LangString_BOOK_DELETE_FAILED;
        return false;
    }
    char path[SD_FILE_PATH_CAPACITY];
    std::snprintf(path, sizeof(path), "%s/%s", IsTtfFileName(file.c_str()) ? SD_PATH_FONT_SRC : SD_PATH_FONTS,
                  file.c_str());
    if (unlink(path) != 0 && errno != ENOENT) {
        err_out = LangString_BOOK_DELETE_FAILED;
        ESP_LOGE(TAG, "font unlink failed errno=%d", errno);
        return false;
    }
    if (unlink((std::string(path) + ".tmp").c_str()) != 0 && errno != ENOENT) {
        ESP_LOGW(TAG, "font temporary file cleanup failed errno=%d", errno);
    }
    ESP_LOGI(TAG, "font deleted kind=%s", IsTtfFileName(file.c_str()) ? "vector" : "bitmap");
    return true;
}

void StartReadFontScan(bool locate_current) {
    auto& settings = Book_State().settings;
    ++settings.font_list_revision;
    settings.font_requested_us = esp_timer_get_time();
    settings.font_loading_shown = false;
    settings.font_scan_loading = true;
    settings.font_scan_failed = false;
    // 一次取回全部字型檔再分組分頁（89.25）；定位目前字型改於分組後計算頁碼。
    s_locate_current = locate_current;
    {
        std::lock_guard<std::mutex> lock(s_font_list_cache_mutex);
        s_font_list_seen.clear();
    }
    s_font_cache_hits.store(0);
    s_font_cache_misses.store(0);
    s_font_extract_us.store(0);
    if (locate_current) {
        settings.font_list_page = 0;
    }
    s_font_directory.Request({SD_PATH_FONTS, SD_PATH_FONT_SRC}, FontDirectoryFilter, 0, kFontScanCap, false,
                             FontDirectoryMetadata, false, {}, false, {});
    if (!s_font_scan_timer) {
        s_font_scan_timer = lv_timer_create(ReadFontScanTick, 100, nullptr);
    }
    if (s_font_directory.Cached(0)) {
        ReadFontScanTick(nullptr);
    }
    if (!s_font_scan_timer && settings.font_scan_loading) {
        settings.font_scan_loading = false;
        settings.font_scan_failed = true;
        ESP_LOGE(TAG, "font page timer creation failed");
    }
}

void CancelReadFontScan() {
    s_font_directory.Cancel();
    if (s_font_scan_timer) {
        lv_timer_del(s_font_scan_timer);
    }
    s_font_scan_timer = nullptr;
    Book_State().settings.font_scan_loading = false;
    Book_State().settings.font_scan_failed = false;
}

int CurrentFontIndex() {
    auto& st = Book_State();
    const char* cur = BookReaderPrefsFontFile();
    for (int i = 0; i < static_cast<int>(st.settings.font_entries.size()); ++i) {
        if (FontEntryContainsFile(st.settings.font_entries[static_cast<size_t>(i)], cur)) {
            return i;
        }
    }
    return -1;
}

int FontListPageCount() {
    return GroupedFontPageCount();
}

// ---------- EF 名義字號步進（89.23） ----------
// 字型清單分頁載入（每頁 9 項），同字族尺寸可能跨頁；步進改掃 SD 字型
// 目錄檔名（僅 readdir，不讀檔頭），以純函式計算同族目標。

static std::vector<std::string> ScanEfFontFileNames() {
    std::vector<std::string> names;
    SdAccessTransaction transaction;
    if (!transaction) {
        return names;
    }
    DIR* dir = opendir(SD_PATH_FONTS);
    if (!dir) {
        return names;
    }
    while (const dirent* item = readdir(dir)) {
        if (item->d_name[0] == '.' || !SdIsValidFileName(item->d_name)) {
            continue;
        }
        if (EfNameEndsWithEf(item->d_name)) {
            names.emplace_back(item->d_name);
        }
    }
    closedir(dir);
    return names;
}

static int FindEfFileIndex(const std::vector<std::string>& names, const char* file) {
    if (!file) {
        return -1;
    }
    for (int i = 0; i < static_cast<int>(names.size()); ++i) {
        if (names[static_cast<size_t>(i)] == file) {
            return i;
        }
    }
    return -1;
}

int EfCurrentNominalSize() {
    const char* file = BookReaderPrefsFontFile();
    const int index = CurrentFontIndex();
    auto& st = Book_State();
    const int fallback = index >= 0 ? st.settings.font_entries[static_cast<size_t>(index)].size_px
                                    : BookFont()->line_height;
    return file ? EfNominalSize(file, fallback) : fallback;
}

std::vector<int> EfCurrentFamilySizes() {
    const std::vector<std::string> names = ScanEfFontFileNames();
    const char* current_file = BookReaderPrefsFontFile();
    // 分組字族（89.25）：尺寸來自去重後成員（misans 25 優先統一命名）。
    const std::string key = EfGroupedFamilyKey(current_file ? current_file : "");
    if (!key.empty()) {
        return EfGroupSizes(EfGroupMembers(names, key));
    }
    std::vector<int> sizes;
    const int current = FindEfFileIndex(names, current_file);
    for (const EfFamilyEntry& entry : EfFamilyEntries(names, current)) {
        sizes.push_back(entry.size);
    }
    std::sort(sizes.begin(), sizes.end());
    sizes.erase(std::unique(sizes.begin(), sizes.end()), sizes.end());
    return sizes;
}

bool ApplyEfFontSize(int nominal_size) {
    const std::vector<std::string> names = ScanEfFontFileNames();
    const char* current_file = BookReaderPrefsFontFile();
    std::string target_file;
    const std::string key = EfGroupedFamilyKey(current_file ? current_file : "");
    if (!key.empty()) {
        for (const EfGroupMember& member : EfGroupMembers(names, key)) {
            if (member.size == nominal_size) {
                target_file = names[static_cast<size_t>(member.index)];
                break;
            }
        }
    } else {
        const int current = FindEfFileIndex(names, current_file);
        for (const EfFamilyEntry& entry : EfFamilyEntries(names, current)) {
            if (entry.size == nominal_size) {
                target_file = names[static_cast<size_t>(entry.index)];
                break;
            }
        }
    }
    if (target_file.empty() || !PrepareBookFont(target_file.c_str(), 0)) {
        return false;
    }
    RequestSettingsSheetPaint();
    ScheduleLayoutApply(true);
    StartReadFontScan(true);
    return true;
}

// ---------- TTF 导入转换面板（覆盖设置卡；转换 worker 独立，UI 只轮询） ----------

void FormatFontListName(const std::string& file, char* out, size_t out_len) {
    if (!out || !out_len) {
        return;
    }
    std::string stem = file;
    const size_t dot = stem.rfind('.');
    if (dot != std::string::npos) {
        stem.resize(dot);
    }
    if (stem.empty()) {
        stem = file;
    }
    const size_t bytes = SdUtf8PrefixLength(stem.c_str(), out_len - 1);
    std::memcpy(out, stem.data(), bytes);
    out[bytes] = '\0';
}

void ExitFontMultiMode(bool paint) {
    auto& st = Book_State();
    st.settings.font_multi = false;
    st.settings.font_suppress_click_until_us = 0;
    st.settings.font_suppress_click_idx = -1;
    st.settings.font_suppress_next_click = false;
    st.settings.font_selected.clear();
    if (paint) {
        RequestSettingsSheetPaint();
    } else {
        RefreshFontMultiFooter();
    }
}

void EnterFontMultiModeSelect(int idx) {
    auto& st = Book_State();
    st.settings.font_multi = true;
    st.settings.font_selected.clear();
    ToggleFontItemSelected(idx);
    RequestSettingsSheetPaint();
}

void RefreshFontMultiFooter() {
    auto& st = Book_State();
    if (st.settings.font_multi) {
        if (st.settings.sheet_font_multi_bar != nullptr && lv_obj_is_valid(st.settings.sheet_font_multi_bar)) {
            lv_obj_clear_flag(st.settings.sheet_font_multi_bar, LV_OBJ_FLAG_HIDDEN);
        }
        if (st.settings.sheet_font_title != nullptr && lv_obj_is_valid(st.settings.sheet_font_title)) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), LangString_BOOK_SELECTED_FMT, FontSelectedCount());
            lv_label_set_text(st.settings.sheet_font_title, buf);
            lv_obj_set_style_text_opa(st.settings.sheet_font_title, LV_OPA_COVER, 0);
        }
    } else {
        if (st.settings.sheet_font_multi_bar != nullptr && lv_obj_is_valid(st.settings.sheet_font_multi_bar)) {
            lv_obj_add_flag(st.settings.sheet_font_multi_bar, LV_OBJ_FLAG_HIDDEN);
        }
        if (st.settings.sheet_font_title != nullptr && lv_obj_is_valid(st.settings.sheet_font_title)) {
            lv_label_set_text(st.settings.sheet_font_title, LangString_BOOK_FONT_TITLE);
            lv_obj_set_style_text_opa(st.settings.sheet_font_title, LV_OPA_70, 0);
        }
    }
}

static const std::vector<std::string>& FontEntryMembers(const ReadFontEntry& entry) {
    // member_files 為空時以代表檔為唯一成員（防禦性回退）。
    static const std::vector<std::string> kEmpty;
    return entry.member_files.empty() ? kEmpty : entry.member_files;
}

bool FontItemSelected(int idx) {
    const auto& settings = Book_State().settings;
    if (idx < 0 || idx >= static_cast<int>(settings.font_entries.size())) {
        return false;
    }
    const auto& entry = settings.font_entries[idx];
    const auto& members = FontEntryMembers(entry);
    if (members.empty()) {
        return std::find(settings.font_selected.begin(), settings.font_selected.end(), entry.file) !=
               settings.font_selected.end();
    }
    // 字族卡：全部成員皆已選才算選取（89.25）。
    for (const std::string& file : members) {
        if (std::find(settings.font_selected.begin(), settings.font_selected.end(), file) ==
            settings.font_selected.end()) {
            return false;
        }
    }
    return true;
}

int FontSelectedCount() {
    return static_cast<int>(Book_State().settings.font_selected.size());
}

void ToggleFontItemSelected(int idx) try {
    auto& settings = Book_State().settings;
    if (settings.font_scan_loading || idx < 0 || idx >= static_cast<int>(settings.font_entries.size())) {
        return;
    }
    // 字族卡一次切換全部成員（刪除即刪整個字族，89.25）。
    const auto& entry = settings.font_entries[idx];
    const auto& members = FontEntryMembers(entry);
    const std::vector<std::string> targets = members.empty() ? std::vector<std::string>{entry.file} : members;
    const bool all_selected = FontItemSelected(idx);
    for (const std::string& file : targets) {
        const auto found = std::find(settings.font_selected.begin(), settings.font_selected.end(), file);
        if (all_selected) {
            if (found != settings.font_selected.end()) {
                settings.font_selected.erase(found);
            }
        } else if (found == settings.font_selected.end()) {
            settings.font_selected.push_back(file);
        }
    }
} catch (const std::bad_alloc&) {
    ESP_LOGW(TAG, "font selection allocation failed; selection unchanged");
}

void OnFontMultiCancel(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    if (Book_State().reader.opening.load()) {
        return;
    }
    ExitFontMultiMode(true);
}

void OnFontMultiSelectAll(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    auto& st = Book_State();
    if (!st.settings.font_multi || st.settings.font_entries.empty() || st.reader.opening.load()) {
        return;
    }

    if (st.settings.font_scan_loading) {
        return;
    }
    const int n = static_cast<int>(st.settings.font_entries.size());
    bool clear = n > 0;
    for (int i = 0; i < n; ++i) {
        clear = clear && FontItemSelected(i);
    }
    for (int i = 0; i < n; ++i) {
        if (FontItemSelected(i) == clear) {
            ToggleFontItemSelected(i);
        }
    }
    RequestSettingsSheetPaint();
}

static void DeleteSelectedFonts() {
    auto& st = Book_State();
    if (!st.settings.font_multi || ReaderWorkersBusy()) {
        return;
    }

    if (FontSelectedCount() <= 0) {
        return;
    }

    const std::string cur = BookReaderPrefsFontFile();
    if (st.settings.font_scan_loading) {
        return;
    }
    const bool touch_cur = std::find(st.settings.font_selected.begin(), st.settings.font_selected.end(), cur) !=
                           st.settings.font_selected.end();
    PowerNeedHold awake(PowerNeed::StandbyInhibit);
    std::vector<std::string> selected;
    try {
        selected = st.settings.font_selected;
    } catch (const std::bad_alloc&) {
        ESP_LOGW(TAG, "font delete snapshot allocation failed; selection retained");
        return;
    }

    // 先卸当前 epdfont 并立刻把 session/正文绑到安全字体，再 unlink。
    // 只 Release 不重绑：正文 style 仍握已释放的 lv_font → InstrFetchProhibited。
    // 漫画中只保存字体选择，实际加载的字库可能与偏好不同，删除前统一解绑。
    if (touch_cur || ReaderPageImagesHint()) {
        const auto fallback = std::find_if(
            st.settings.font_entries.begin(), st.settings.font_entries.end(), [&](const ReadFontEntry& entry) {
                return !FontItemSelected(static_cast<int>(&entry - st.settings.font_entries.data()));
            });
        const char* file =
            fallback == st.settings.font_entries.end() ? kBookReaderDefaultFontFile : fallback->file.c_str();
        BookReaderPrefsSetFontFile(file, IsTtfFileName(file) ? 40 : 0);
        ReleaseBookFont();
        if (st.reader.session && st.reader.session->IsOpen()) {
            BindSessionLayoutPrefs(*st.reader.session);
            const bool keep_sheet = (st.reader.read_chrome == BookUiState::ReadChrome::kSettings);
            RenderReaderPage();
            if (keep_sheet) {
                EnsureSettingsSheetAfterLayout();
            }
        }
    }

    for (const auto& file : selected) {
        std::string err;
        if (!DeleteReadFontFile(file, err)) {
            ScreenShowToast(LangString_BOOK_DELETE_FAILED);
        }
    }

    const bool need_layout = touch_cur;

    st.settings.font_multi = false;
    st.settings.font_suppress_click_until_us = 0;
    st.settings.font_suppress_click_idx = -1;
    st.settings.font_suppress_next_click = false;
    st.settings.font_selected.clear();
    s_font_directory.Cancel();
    st.settings.font_list_page = 0;
    StartReadFontScan();
    // 空列表需重建空态；否则原地刷行
    if (st.settings.font_entries.empty() || !SettingsSheetWidgetsReady()) {
        RebuildSettingsSheet();
    } else {
        RequestSettingsSheetPaint();
    }
    if (need_layout) {
        ScheduleLayoutApply(true);
    }
}

void OnFontMultiRemove(lv_event_t* e) {
    lv_event_stop_bubbling(e);
    if (FontSelectedCount() > 0 && !ReaderWorkersBusy()) {
        ScreenConfirmDelete(lv_screen_active(), DeleteSelectedFonts);
    }
}

void OnSheetFontLongPressed(lv_event_t* e) {
    if (Book_State().settings.font_scan_loading) {
        return;
    }
    lv_event_stop_bubbling(e);
    if (Book_State().reader.opening.load()) {
        return;
    }
    lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_target(e));
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target)));
    auto& st = Book_State();
    if (idx < 0 || idx >= static_cast<int>(st.settings.font_entries.size())) {
        return;
    }
    if (!st.settings.font_multi) {
        st.settings.font_suppress_click_idx = idx;
        st.settings.font_suppress_click_until_us = esp_timer_get_time() + kFontSuppressRowClickUs;
        st.settings.font_suppress_next_click = true;
        EnterFontMultiModeSelect(idx);
        return;
    }
    ToggleFontItemSelected(idx);
    RequestSettingsSheetPaint();
}

void OnSheetFontSelect(lv_event_t* e) {
    if (Book_State().settings.font_scan_loading) {
        return;
    }
    lv_event_stop_bubbling(e);
    if (Book_State().reader.opening.load()) {
        return;
    }
    lv_obj_t* target = static_cast<lv_obj_t*>(lv_event_get_target(e));
    const int idx = static_cast<int>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(target)));
    auto& st = Book_State();
    if (idx < 0 || idx >= static_cast<int>(st.settings.font_entries.size())) {
        return;
    }
    // 长按进多选后松手常冒 CLICKED；设置卡刷屏可能超过短时间窗，故优先吃掉下一次同项点击
    if (st.settings.font_suppress_next_click && idx == st.settings.font_suppress_click_idx) {
        st.settings.font_suppress_next_click = false;
        return;
    }
    if (idx == st.settings.font_suppress_click_idx && esp_timer_get_time() < st.settings.font_suppress_click_until_us) {
        return;
    }
    if (st.settings.font_multi) {
        ToggleFontItemSelected(idx);
        RequestSettingsSheetPaint();
        return;
    }
    const auto& selected = st.settings.font_entries[static_cast<size_t>(idx)];
    const char* file = selected.file.c_str();
    if (!PrepareBookFont(file, IsTtfFileName(file)
                                   ? std::max(20, BookReaderPrefsFontSize() > 0 ? BookReaderPrefsFontSize() : 40)
                                   : 0)) {
        return;
    }
    RequestSettingsSheetPaint();
    ScheduleLayoutApply(true);
}
