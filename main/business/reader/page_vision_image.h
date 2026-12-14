#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "reader_types.h"

/**
 * @brief 頁面圖整頁問 AI 的取圖：當前頁條目 → 可上傳的 JPEG bytes。
 *
 * 策略（page_vision_plan.h）：JPEG 條目 ≤4MB 原始直送（彩色不經
 * 灰階化）；PNG 或超大 JPEG 解碼 L8（fit 1368×2048）後以 S31 硬體
 * JPEG 編碼（灰階 q85）重編；非 JPEG／PNG 或條目 >8MB 明確拒絕，
 * 由 UI 提示經 Drive 轉換。自開文件物件讀取，不與頁面圖預取共用
 * 的文件／ZIP 流搶用；呼叫端須在背景任務執行（讀 SD＋解碼＋編碼）。
 */
enum class PageVisionImageError : uint8_t {
    kNone = 0,
    kLoadFailed,   // 條目讀取失敗（SD／檔案問題，非格式問題）
    kUnsupported,  // 非 JPEG／PNG，或硬體編碼不可用
    kTooLarge,     // 條目超過讀入上限
};

bool LoadPageVisionJpeg(const std::string& book_path, BookFormat format, const std::string& href,
                        std::vector<uint8_t>& jpeg_out, PageVisionImageError& error);

struct RasterImage;

/**
 * @brief 當前頁條目解碼為 L8 縮圖（fit max_w×max_h）。
 *
 * 問題頁縮圖的快取 miss 補救：自開文件串流解碼（JPEG／PNG／彩色
 * 皆轉 L8，WebP 等不支援格式回 false），不與頁面圖預取共用文件。
 * 呼叫端須在背景任務執行。
 */
bool LoadPageThumbnailL8(const std::string& book_path, BookFormat format, const std::string& href,
                         int max_w, int max_h, RasterImage& out);
