#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include "business/wallpaper/wallpaper_mode.h"

// 閱讀中待機封面（純函式、無 ESP-IDF 相依，可主機測試）。
//
// 閱讀畫面進入待機時，以目前書籍封面取代待機桌布／經典待機；
// 非閱讀待機、無封面或快取未就緒時一律退回既有待機 variant。

enum class ReadingStandbyCoverMode : uint8_t {
    Off = 0,           // 關閉：維持既有待機行為
    CoverOnly = 1,     // A 純封面
    CoverInfo = 2,     // B 封面＋資訊卡（預設）
    CoverProgress = 3, // C 封面＋書名進度
};

/** @brief 由 NVS 儲存值推導模式；缺失（<0）或非法值退回預設 B。 */
inline ReadingStandbyCoverMode ReadingStandbyCoverModeFromStored(int32_t stored) {
    switch (stored) {
        case static_cast<int32_t>(ReadingStandbyCoverMode::Off):
            return ReadingStandbyCoverMode::Off;
        case static_cast<int32_t>(ReadingStandbyCoverMode::CoverOnly):
            return ReadingStandbyCoverMode::CoverOnly;
        case static_cast<int32_t>(ReadingStandbyCoverMode::CoverInfo):
            return ReadingStandbyCoverMode::CoverInfo;
        case static_cast<int32_t>(ReadingStandbyCoverMode::CoverProgress):
            return ReadingStandbyCoverMode::CoverProgress;
        default:
            return ReadingStandbyCoverMode::CoverInfo;
    }
}

/** @brief 是否以封面 variant 進入待機：模式開啟、當下在閱讀畫面、封面快取就緒，三者缺一不可。 */
inline bool ReadingStandbyCoverShouldUse(ReadingStandbyCoverMode mode, bool on_reading_screen, bool cover_ready) {
    return mode != ReadingStandbyCoverMode::Off && on_reading_screen && cover_ready;
}

// 兩層待機模型：一般待機＝既有經典／桌布模式；閱讀中待機＝封面模式
// 覆蓋一般待機，僅閱讀中且有封面時生效。關機槽完全不受影響。
enum class StandbyDisplayKind : uint8_t {
    Classic = 0,           // 經典待機（未選待機桌布）
    WallpaperFullscreen,   // 待機桌布：全螢幕
    WallpaperOverlay,      // 待機桌布：透明疊加
    WallpaperInfo,         // 待機桌布：全螢幕＋資訊卡
    CoverOnly,             // 閱讀封面 A
    CoverInfo,             // 閱讀封面 B
    CoverProgress,         // 閱讀封面 C
};

/** @brief 待機實際顯示判定（優先序唯一來源，standby_screen 與主機測試共用）。 */
inline StandbyDisplayKind ResolveStandbyDisplay(ReadingStandbyCoverMode cover_mode, bool on_reading_screen,
                                                bool cover_ready, bool has_standby_wallpaper,
                                                WallpaperDisplayMode wallpaper_mode) {
    if (ReadingStandbyCoverShouldUse(cover_mode, on_reading_screen, cover_ready)) {
        switch (cover_mode) {
            case ReadingStandbyCoverMode::CoverOnly:
                return StandbyDisplayKind::CoverOnly;
            case ReadingStandbyCoverMode::CoverProgress:
                return StandbyDisplayKind::CoverProgress;
            default:
                return StandbyDisplayKind::CoverInfo;
        }
    }
    if (!has_standby_wallpaper) {
        return StandbyDisplayKind::Classic;
    }
    switch (wallpaper_mode) {
        case WallpaperDisplayMode::OverlayAlpha:
            return StandbyDisplayKind::WallpaperOverlay;
        case WallpaperDisplayMode::InfoOverlay:
            return StandbyDisplayKind::WallpaperInfo;
        default:
            return StandbyDisplayKind::WallpaperFullscreen;
    }
}

/**
 * @brief B 版資訊卡是否顯示清單卡：與桌布「全螢幕＋資訊」共用同一
 * 清單卡開關值（同一 NVS），不另建一份；非 B 版面不顯示。
 */
inline bool ReadingStandbyCoverInfoTodosEnabled(ReadingStandbyCoverMode mode, bool shared_info_todos) {
    return mode == ReadingStandbyCoverMode::CoverInfo && shared_info_todos;
}

struct ReadingStandbyRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

/** @brief 將 src 等比 fit 進 box 並置中（可放大、不裁切）；任一尺寸非法回傳空矩形。 */
inline ReadingStandbyRect ReadingStandbyFitRect(int src_w, int src_h, ReadingStandbyRect box) {
    if (src_w <= 0 || src_h <= 0 || box.w <= 0 || box.h <= 0) {
        return {};
    }
    int w = box.w;
    int h = static_cast<int>(static_cast<int64_t>(src_h) * box.w / src_w);
    if (h > box.h) {
        h = box.h;
        w = static_cast<int>(static_cast<int64_t>(src_w) * box.h / src_h);
    }
    w = std::max(1, std::min(w, box.w));
    h = std::max(1, std::min(h, box.h));
    return {box.x + (box.w - w) / 2, box.y + (box.h - h) / 2, w, h};
}

struct ReadingStandbyLayout {
    ReadingStandbyRect cover; // 封面實際繪製矩形（fit 後）
    ReadingStandbyRect text;  // C 版面書名進度區；A/B 為空
};

/**
 * @brief 三版面幾何。A/B：封面 fit 全螢幕置中、上下留白供資訊卡落點；
 * C：封面縮進上方框（寬 73%、高 62%），下方留書名進度區。
 */
inline ReadingStandbyLayout ReadingStandbyCoverLayout(ReadingStandbyCoverMode mode, int screen_w, int screen_h,
                                                      int cover_w, int cover_h) {
    ReadingStandbyLayout layout;
    if (screen_w <= 0 || screen_h <= 0 || cover_w <= 0 || cover_h <= 0) {
        return layout;
    }
    if (mode == ReadingStandbyCoverMode::CoverProgress) {
        const int box_w = screen_w * 73 / 100;
        const int box_h = screen_h * 62 / 100;
        const ReadingStandbyRect box{(screen_w - box_w) / 2, screen_h * 6 / 100, box_w, box_h};
        layout.cover = ReadingStandbyFitRect(cover_w, cover_h, box);
        const int text_w = screen_w * 84 / 100;
        const int text_y = box.y + box.h + screen_h * 3 / 100;
        layout.text = {(screen_w - text_w) / 2, text_y, text_w, std::max(0, screen_h - text_y - screen_h * 4 / 100)};
        return layout;
    }
    layout.cover = ReadingStandbyFitRect(cover_w, cover_h, {0, 0, screen_w, screen_h});
    return layout;
}

/** @brief 進入待機當下的閱讀快照（C 版面與封面來源共用）。 */
struct ReadingStandbySnapshot {
    bool valid = false;        // 當下在閱讀畫面且 session 已開啟
    std::string book_path;     // 目前書籍絕對路徑
    std::string title;         // 書名（OPF 標題或檔名）
    int page_current = 1;      // 與閱讀底欄同口徑的目前頁（CBZ 為全書頁序）
    int page_total = 1;        // 與閱讀底欄同口徑的總頁
    int percent_x10 = -1;      // 閱讀進度千分比；-1 表示底欄顯示 --%（結構未就緒）
    bool pages_known = true;   // false 時底欄頁碼為 --/--
};

/** @brief 進度千分比夾限 0..1000；負值（未知）保持 -1。 */
inline int ReadingStandbyClampPercentX10(int percent_x10) {
    if (percent_x10 < 0) {
        return -1;
    }
    return std::min(percent_x10, 1000);
}
