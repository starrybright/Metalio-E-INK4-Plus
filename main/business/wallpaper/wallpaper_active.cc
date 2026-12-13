#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <esp_log.h>
#include <sys/stat.h>
#include "business/wallpaper/wallpaper_active.h"
#include "business/wallpaper/wallpaper_selection_guard.h"
#include "assets/lang_config.h"
#include "assets/lang_screen.h"
#include "boards/common/storage/SdCardManager.hpp"
#include "infra/storage/sd_paths.h"
#include "infra/storage/settings.h"
#include "sysmgmt/tasks/task_executor.h"

static constexpr const char* kLogTag = "WpActive";
static constexpr const char* kNvsNs = "wallpaper";
static constexpr const char* kNvsKeyShutdown = "shutdown";
static constexpr const char* kNvsKeyStandby = "standby";
static constexpr size_t kNameMax = SD_FILE_NAME_MAX_BYTES;

enum class WallpaperActiveSlot : uint8_t { Shutdown = 0, Standby = 1, Reading = 2, Count = 3 };

static char s_names[static_cast<size_t>(WallpaperActiveSlot::Count)][kNameMax + 1] = {};
static std::atomic<bool> s_cache_ready{false};
static std::mutex s_operation_mutex; // 持久化与灌入串行，不在此锁内调用UI
static std::mutex s_cache_mutex; // 只保护名称快照，不覆盖磁盘访问
static std::atomic<bool> s_standby_selected{false};
static std::atomic<uint8_t> s_mode[static_cast<size_t>(WallpaperActiveSlot::Count)]{};  // WallpaperDisplayMode
static std::atomic<bool> s_info_todos{true};  // 資訊疊加清單卡開關（A 版預設開）
static std::atomic<uint8_t> s_read_cover_mode{static_cast<uint8_t>(ReadingStandbyCoverMode::CoverInfo)};
static std::atomic<int32_t> s_read_cover_pending{-1};  // 待寫入 NVS 的版面值；-1 無待寫
static std::atomic<int32_t> s_info_todos_pending{-1};  // 待寫入 NVS 的清單卡開關；-1 無待寫
static std::atomic<bool> s_read_cover_writer_running{false};

static const char* NvsKeyFor(WallpaperActiveSlot slot) {
    if (slot == WallpaperActiveSlot::Reading) {
        return "reading";
    }
    return slot == WallpaperActiveSlot::Standby ? kNvsKeyStandby : kNvsKeyShutdown;
}

static const char* SlotTag(WallpaperActiveSlot slot) {
    if (slot == WallpaperActiveSlot::Reading) {
        return "reading";
    }
    return slot == WallpaperActiveSlot::Standby ? "standby" : "shutdown";
}

static const char* OverlayKey(WallpaperActiveSlot slot) {
    if (slot == WallpaperActiveSlot::Reading) {
        return nullptr;
    }
    return slot == WallpaperActiveSlot::Standby ? "stb_overlay" : "off_overlay";
}

// 89.12 起待機槽位另存模式列舉；關機槽位維持舊布林（模式由布林推導）。
static const char* ModeKey(WallpaperActiveSlot slot) {
    return slot == WallpaperActiveSlot::Standby ? "stb_mode" : nullptr;
}

static constexpr const char* kInfoTodosKey = "stb_info_todos";
// 閱讀待機封面版面；獨立鍵，清除待機桌布或降版都不影響既有桌布設定。
static constexpr const char* kReadCoverKey = "stb_read_cover";

static bool FileExistsRegular(const char* path) {
    struct stat st{};
    return path != nullptr && stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static std::string AbsPathForName(const std::string& name) {
    std::string path = SD_PATH_WALLPAPER;
    if (!path.empty() && path.back() != '/') {
        path.push_back('/');
    }
    path.append(name);
    return path;
}

// 仅允许壁纸根目录内的单段文件名。
static bool IsSafeWallpaperBasename(const char* name) {
    return SdIsValidFileName(name);
}

static std::string BasenameOf(const char* path_or_name) {
    if (path_or_name == nullptr || path_or_name[0] == '\0') {
        return {};
    }
    const std::string prefix = std::string(SD_PATH_WALLPAPER) + "/";
    const char* base =
        std::strncmp(path_or_name, prefix.c_str(), prefix.size()) == 0 ? path_or_name + prefix.size() : path_or_name;
    if (!IsSafeWallpaperBasename(base)) {
        return {};
    }
    return base;
}

static void SetSlotCache(WallpaperActiveSlot slot, const char* name) {
    std::lock_guard<std::mutex> lock(s_cache_mutex);
    const size_t i = static_cast<size_t>(slot);
    if (name == nullptr || name[0] == '\0') {
        s_names[i][0] = '\0';
        s_mode[i].store(static_cast<uint8_t>(WallpaperDisplayMode::Fullscreen));
    } else {
        std::snprintf(s_names[i], sizeof(s_names[i]), "%s", name);
    }
    if (slot == WallpaperActiveSlot::Standby) {
        s_standby_selected.store(name != nullptr && name[0] != '\0', std::memory_order_release);
    }
}

static std::string SlotName(WallpaperActiveSlot slot) {
    std::lock_guard<std::mutex> lock(s_cache_mutex);
    return s_names[static_cast<size_t>(slot)];
}

static void MarkCacheReady() {
    s_cache_ready.store(true, std::memory_order_release);
}

static bool PersistSlotToNvs(WallpaperActiveSlot slot, const char* name,
                             WallpaperDisplayMode mode = WallpaperDisplayMode::Fullscreen) {
    Settings settings(kNvsNs, true);
    const char* key = NvsKeyFor(slot);
    const char* overlay_key = OverlayKey(slot);
    const char* mode_key = ModeKey(slot);
    if (name == nullptr || name[0] == '\0') {
        settings.EraseKey(key);
        if (overlay_key) {
            settings.EraseKey(overlay_key);
        }
        if (mode_key) {
            settings.EraseKey(mode_key);
        }
    } else {
        settings.SetString(key, name);
        if (overlay_key) {
            // 同步寫舊布林：降版回舊韌體時資訊模式讀作全螢幕，選擇不遺失。
            settings.SetBool(overlay_key, WallpaperModeLegacyOverlay(mode));
        }
        if (mode_key) {
            settings.SetInt(mode_key, static_cast<int32_t>(mode));
        }
    }
    return settings.Commit();
}

// 讀取 NVS 選擇原文並標記合法性；不合法也不清除（見 guard 判定），
// 只有使用者明確清除／刪檔（ClearSlot／ClearSlotIfMatches）才清 NVS。
static std::string ReadSlotNameFromNvs(Settings& settings, WallpaperActiveSlot slot, bool* name_valid) {
    const std::string name = settings.GetString(NvsKeyFor(slot), "");
    if (name_valid != nullptr) {
        *name_valid = !name.empty() && IsSafeWallpaperBasename(name.c_str());
    }
    return name;
}

static void LoadAllFromNvsIntoCache() {
    // 先灌入所有槽；若 SD 未挂载则延迟标记缓存已就绪。
    bool defer_ready = false;
    {
        Settings settings(kNvsNs, false);
        if (s_info_todos_pending.load() < 0) {
            s_info_todos.store(settings.GetBool(kInfoTodosKey, true));
        }
        // 使用者剛改過但背景寫入未完成時，快取比 NVS 新，不可被舊值蓋回。
        if (s_read_cover_pending.load() < 0) {
            s_read_cover_mode.store(static_cast<uint8_t>(
                ReadingStandbyCoverModeFromStored(settings.GetInt(kReadCoverKey, -1))));
        }
    }
    for (uint8_t s = 0; s < static_cast<uint8_t>(WallpaperActiveSlot::Count); ++s) {
        const WallpaperActiveSlot slot = static_cast<WallpaperActiveSlot>(s);
        Settings settings(kNvsNs, false);
        const char* overlay_key = OverlayKey(slot);
        const char* mode_key = ModeKey(slot);
        const bool legacy_overlay = overlay_key && settings.GetBool(overlay_key, false);
        const int32_t stored_mode = mode_key ? settings.GetInt(mode_key, -1) : -1;
        s_mode[s].store(static_cast<uint8_t>(WallpaperModeFromStored(stored_mode, legacy_overlay)));
        bool name_valid = false;
        const std::string name = ReadSlotNameFromNvs(settings, slot, &name_valid);
        if (name.empty()) {
            SetSlotCache(slot, "");
            continue;
        }
        const bool file_available = name_valid && FileExistsRegular(AbsPathForName(name).c_str());
        const WallpaperHydrateAction action =
            WallpaperHydrateDecide(true, name_valid, file_available, false);
        if (action == WallpaperHydrateAction::UseSelection) {
            SetSlotCache(slot, name.c_str());
            ESP_LOGI(kLogTag, "hydrate wallpaper slot=%s selected=1", SlotTag(slot));
            continue;
        }
        // 檔案暫時不可用（掛載競態、卡片暫離、外部刪檔）或檔名不合法：
        // 絕不永久清除 NVS 選擇與模式，否則清除動作還會經鏡像同步把
        // JSON 檔名洗成空字串、連還原來源一起消失（2026-12-13 實機 bug）。
        // 保留快取選擇供待機入口判斷（解碼失敗退回經典），defer ready
        // 讓下次 hydrate 在檔案回來後自動恢復。
        if (name_valid) {
            SetSlotCache(slot, name.c_str());
        } else {
            SetSlotCache(slot, "");
            // SetSlotCache 空名會把模式快取重置；還原 NVS 模式供還原後使用。
            s_mode[s].store(static_cast<uint8_t>(WallpaperModeFromStored(stored_mode, legacy_overlay)));
        }
        defer_ready = true;
        ESP_LOGW(kLogTag, "hydrate wallpaper unavailable slot=%s valid=%d mounted=%d action=keep", SlotTag(slot),
                 name_valid ? 1 : 0, SdCardManager::GetInstance().IsMounted() ? 1 : 0);
    }
    if (!defer_ready) {
        MarkCacheReady();
    }
}

static std::string GetSlotFilename(WallpaperActiveSlot slot) {
    if (!s_cache_ready.load(std::memory_order_acquire)) {
        return {};
    }
    const std::string name = SlotName(slot);
    if (name.empty()) {
        return {};
    }
    // 文件可能已被删；此处只返回空，不直接清理 NVS。
    const std::string path = AbsPathForName(name);
    if (!FileExistsRegular(path.c_str())) {
        return {};
    }
    return name;
}

static bool SetSlotFromFile(WallpaperActiveSlot slot, const char* path_or_name, std::string& err_out,
                            WallpaperDisplayMode mode) {
    std::lock_guard<std::mutex> lock(s_operation_mutex);
    err_out.clear();
    const std::string name = BasenameOf(path_or_name);
    if (name.empty()) {
        err_out = LangString_WALLPAPER_NAME_INVALID;
        return false;
    }

    const std::string src = AbsPathForName(name);
    const std::string prefix = std::string(SD_PATH_WALLPAPER) + "/";
    if (src.rfind(prefix, 0) != 0) {
        err_out = LangString_WALLPAPER_PATH_INVALID;
        return false;
    }
    if (!FileExistsRegular(src.c_str())) {
        err_out = LangString_WALLPAPER_FILE_MISSING;
        return false;
    }

    // 若尚未 hydrate，先灌入所有槽再更新当前槽，避免覆盖其他槽状态。
    if (!s_cache_ready.load(std::memory_order_acquire)) {
        LoadAllFromNvsIntoCache();
    }
    if (!PersistSlotToNvs(slot, name.c_str(), mode)) {
        err_out = LangString_STORAGE_IO_ERROR;
        return false;
    }
    SetSlotCache(slot, name.c_str());
    s_mode[static_cast<size_t>(slot)].store(static_cast<uint8_t>(mode));
    MarkCacheReady();
    ESP_LOGI(kLogTag, "wallpaper selected slot=%s", SlotTag(slot));
    return true;
}

static bool ClearSlot(WallpaperActiveSlot slot) {
    std::lock_guard<std::mutex> lock(s_operation_mutex);
    if (!s_cache_ready.load(std::memory_order_acquire)) {
        LoadAllFromNvsIntoCache();
    }
    if (!PersistSlotToNvs(slot, nullptr)) {
        ESP_LOGE(kLogTag, "operation=clear slot=%s stage=persist result=failed", SlotTag(slot));
        return false;
    }
    SetSlotCache(slot, "");
    MarkCacheReady();
    ESP_LOGI(kLogTag, "cleared %s wallpaper (user)", SlotTag(slot));
    return true;
}

static void ClearSlotIfMatches(WallpaperActiveSlot slot, const char* filename, bool* any_cleared) {
    if (filename == nullptr || filename[0] == '\0') {
        return;
    }

    bool match = false;
    if (s_cache_ready.load(std::memory_order_acquire)) {
        match = SlotName(slot) == filename;
    }
    // 再对一下 NVS 原文，避免只清缓存漏清 NVS
    {
        Settings settings(kNvsNs, false);
        if (settings.GetString(NvsKeyFor(slot), "") == filename) {
            match = true;
        }
    }
    if (!match) {
        return;
    }

    SetSlotCache(slot, "");
    if (PersistSlotToNvs(slot, nullptr)) {
        ESP_LOGI(kLogTag, "cleared wallpaper slot=%s", SlotTag(slot));
    }
    if (any_cleared != nullptr) {
        *any_cleared = true;
    }
}

static bool TryResolveSlotPath(WallpaperActiveSlot slot, char* out_path, size_t out_len) {
    if (out_path == nullptr || out_len < 8) {
        return false;
    }
    out_path[0] = '\0';

    // 解码任务使用 PSRAM 栈，不能回读可能关闭缓存的 NVS；SD 未就绪时也保留已灌入的选择。
    const std::string name = SlotName(slot);
    if (name.empty() || !IsSafeWallpaperBasename(name.c_str())) {
        return false;
    }

    const std::string path = AbsPathForName(name);
    if (path.size() + 1 > out_len) {
        ESP_LOGW(kLogTag, "%s path too long", SlotTag(slot));
        return false;
    }
    if (!FileExistsRegular(path.c_str())) {
        ESP_LOGW(kLogTag, "wallpaper unavailable slot=%s", SlotTag(slot));
        return false;
    }
    std::snprintf(out_path, out_len, "%s", path.c_str());
    return true;
}

std::string Wallpaper_GetActiveFilename() {
    return GetSlotFilename(WallpaperActiveSlot::Shutdown);
}

std::string Wallpaper_GetStandbyFilename() {
    return GetSlotFilename(WallpaperActiveSlot::Standby);
}

std::string Wallpaper_GetReadingFilename() {
    return GetSlotFilename(WallpaperActiveSlot::Reading);
}

bool Wallpaper_SetReadingFromFile(const char* path, std::string& err_out) {
    return SetSlotFromFile(WallpaperActiveSlot::Reading, path, err_out, WallpaperDisplayMode::Fullscreen);
}

bool Wallpaper_ClearReadingWallpaper() {
    return ClearSlot(WallpaperActiveSlot::Reading);
}

bool Wallpaper_TryResolveReadingWallpaperPath(char* out_path, size_t out_len) {
    return TryResolveSlotPath(WallpaperActiveSlot::Reading, out_path, out_len);
}

bool Wallpaper_HasStandbySelection() {
    return s_standby_selected.load(std::memory_order_acquire);
}

bool Wallpaper_IsOverlay(bool for_standby) {
    return WallpaperModeIsOverlayAlpha(Wallpaper_GetDisplayMode(for_standby));
}

WallpaperDisplayMode Wallpaper_GetDisplayMode(bool for_standby) {
    const size_t i = static_cast<size_t>(for_standby ? WallpaperActiveSlot::Standby : WallpaperActiveSlot::Shutdown);
    return static_cast<WallpaperDisplayMode>(s_mode[i].load());
}

bool Wallpaper_StandbyInfoTodosEnabled() {
    return s_info_todos.load();
}

bool Wallpaper_SetStandbyInfoTodosEnabled(bool enabled, std::string& err_out) {
    std::lock_guard<std::mutex> lock(s_operation_mutex);
    err_out.clear();
    if (!s_cache_ready.load(std::memory_order_acquire)) {
        LoadAllFromNvsIntoCache();
    }
    Settings settings(kNvsNs, true);
    settings.SetBool(kInfoTodosKey, enabled);
    if (!settings.Commit()) {
        err_out = LangString_STORAGE_IO_ERROR;
        return false;
    }
    s_info_todos_pending.store(-1);
    s_info_todos.store(enabled);
    ESP_LOGI(kLogTag, "standby info todos=%d", enabled ? 1 : 0);
    return true;
}

ReadingStandbyCoverMode Wallpaper_ReadingStandbyCoverMode() {
    return ReadingStandbyCoverModeFromStored(s_read_cover_mode.load(std::memory_order_acquire));
}

static void PersistStandbyCoverSettings() {
    for (;;) {
        const int32_t pending_mode = s_read_cover_pending.exchange(-1);
        const int32_t pending_todos = s_info_todos_pending.exchange(-1);
        if (pending_mode < 0 && pending_todos < 0) {
            break;
        }
        Settings settings(kNvsNs, true);
        const bool mode_ok = pending_mode < 0 || settings.SetInt(kReadCoverKey, pending_mode);
        const bool todos_ok = pending_todos < 0 || settings.SetBool(kInfoTodosKey, pending_todos != 0);
        if (!mode_ok || !todos_ok || !settings.Commit()) {
            ESP_LOGW(kLogTag, "standby cover settings persist failed");
            // 寫入失敗保留待寫值，下次設定時再試；快取已生效不回退 UI。
            int32_t empty = -1;
            if (pending_mode >= 0) {
                s_read_cover_pending.compare_exchange_strong(empty, pending_mode);
            }
            empty = -1;
            if (pending_todos >= 0) {
                s_info_todos_pending.compare_exchange_strong(empty, pending_todos);
            }
            break;
        }
        ESP_LOGI(kLogTag, "standby cover settings saved mode=%d todos=%d", static_cast<int>(pending_mode),
                 static_cast<int>(pending_todos));
    }
    s_read_cover_writer_running.store(false, std::memory_order_release);
    // 寫入期間又有新值進來時補跑一輪，避免漏寫。
    if ((s_read_cover_pending.load() >= 0 || s_info_todos_pending.load() >= 0) &&
        !s_read_cover_writer_running.exchange(true, std::memory_order_acq_rel)) {
        if (!TaskExecutor::Schedule(PersistStandbyCoverSettings, TaskDomain::Storage)) {
            s_read_cover_writer_running.store(false, std::memory_order_release);
        }
    }
}

static void ScheduleStandbyCoverSettingsWriter() {
    if (!s_read_cover_writer_running.exchange(true, std::memory_order_acq_rel)) {
        // 內部 RAM 棧的儲存工作任務，避免從 LVGL 的 PSRAM 棧存取 NVS。
        if (!TaskExecutor::Schedule(PersistStandbyCoverSettings, TaskDomain::Storage)) {
            s_read_cover_writer_running.store(false, std::memory_order_release);
            ESP_LOGW(kLogTag, "standby cover settings writer schedule failed");
        }
    }
}

void Wallpaper_SetReadingStandbyCoverMode(ReadingStandbyCoverMode mode) {
    const int32_t value = static_cast<int32_t>(ReadingStandbyCoverModeFromStored(static_cast<int32_t>(mode)));
    s_read_cover_mode.store(static_cast<uint8_t>(value), std::memory_order_release);
    s_read_cover_pending.store(value, std::memory_order_release);
    ScheduleStandbyCoverSettingsWriter();
}

void Wallpaper_SetStandbyInfoTodosEnabledAsync(bool enabled) {
    s_info_todos.store(enabled, std::memory_order_release);
    s_info_todos_pending.store(enabled ? 1 : 0, std::memory_order_release);
    ScheduleStandbyCoverSettingsWriter();
}

bool Wallpaper_SetActiveFromFile(const char* path_or_name, std::string& err_out, bool overlay) {
    return SetSlotFromFile(WallpaperActiveSlot::Shutdown, path_or_name, err_out,
                           overlay ? WallpaperDisplayMode::OverlayAlpha : WallpaperDisplayMode::Fullscreen);
}

bool Wallpaper_SetStandbyFromFile(const char* path_or_name, std::string& err_out, WallpaperDisplayMode mode) {
    return SetSlotFromFile(WallpaperActiveSlot::Standby, path_or_name, err_out, mode);
}

bool Wallpaper_ClearShutdownWallpaper() {
    return ClearSlot(WallpaperActiveSlot::Shutdown);
}

bool Wallpaper_ClearStandbyWallpaper() {
    return ClearSlot(WallpaperActiveSlot::Standby);
}

void Wallpaper_ClearActiveIfMatches(const char* filename) {
    std::lock_guard<std::mutex> lock(s_operation_mutex);
    // 删除文件后，同步清理所有指向它的启用项。
    const bool was_ready = s_cache_ready.load(std::memory_order_acquire);
    bool any = false;
    ClearSlotIfMatches(WallpaperActiveSlot::Shutdown, filename, &any);
    ClearSlotIfMatches(WallpaperActiveSlot::Standby, filename, &any);
    ClearSlotIfMatches(WallpaperActiveSlot::Reading, filename, &any);
    // 未 hydrate 时不要标记 ready，以免把另一槽状态覆盖为空。
    if (any && was_ready) {
        MarkCacheReady();
    }
}

bool Wallpaper_TryResolveActiveWallpaperPath(char* out_path, size_t out_len) {
    return TryResolveSlotPath(WallpaperActiveSlot::Shutdown, out_path, out_len);
}

bool Wallpaper_TryResolveStandbyWallpaperPath(char* out_path, size_t out_len) {
    return TryResolveSlotPath(WallpaperActiveSlot::Standby, out_path, out_len);
}

void Wallpaper_HydrateFromNvsNow() {
    std::lock_guard<std::mutex> lock(s_operation_mutex);
    // 不因 cache_ready 提早返回：鏡像同步可能在開機後才把 JSON 還原的
    // 選擇寫回 NVS，進桌布 App 時重灌才能看見已選用狀態。待寫的封面/
    // 清單卡值在 LoadAll 內有 pending 保護，不會被舊 NVS 蓋回。
    LoadAllFromNvsIntoCache();
}
