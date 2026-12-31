#pragma once

#include <atomic>
#include <cstddef>
#include "list_thumbnail_cache.h"

// 封面缓存按书籍相对路径标识保存，灰阶屏优先使用 .a2l8，保留 .a2i1 作为回退。

/** @brief 生成集中封面缓存路径，兼容 A2L8 和 A2I1；失败返回 false。 */
bool BookCoverSidecarPath(const char* book_path, char* out, size_t out_sz);

/** @brief 查询封面缓存的编码和尺寸是否满足当前面板及显示区域要求。 */
bool BookCoverSidecarAdequate(const char* book_path, int need_w, int need_h);

/** @brief 从 EPUB、EBOOK 或 MOBI 提取并原子保存封面，灰阶屏单独写入 A2L8。 */
bool SaveBookCoverSidecar(const char* book_path);

/** @brief 保存已解码的 L8 封面，仅在尺寸更大时覆盖已有缓存。 */
bool SaveBookCoverSidecarFromL8(const char* book_path, const RasterImage& l8);

/** @brief 删除封面缓存；路径无效或无文件时直接返回。 */
void DeleteBookCoverSidecar(const char* book_path);

/** @brief 按指定布局加载封面，铺满时直接生成目标尺寸的居中裁切图，支持协作取消。 */
bool BookCoverLoader_LoadBookDetailCover(BookInfo& info, int max_w, int max_h, RasterImage& out,
                                        ThumbnailFit fit, const std::atomic<bool>* abort = nullptr);

// 閱讀待機封面快取：與書架旁路分開的待機尺寸 .stb.a2l8（fit 目標框、
// 小封面放大到框邊），開書後低優先背景預備，按電源鍵時直接讀檔顯示。

/** @brief 生成待機封面快取路徑；非書庫路徑回傳 false。 */
bool BookStandbyCoverCachePath(const char* book_path, char* out, size_t out_sz);

/**
 * @brief 開書後背景預備待機封面快取（低優先、延遲重解碼，不拖慢首頁與鄰頁預取）。
 * 快取已足夠時快速標記就緒；無封面（TXT／EPUB 無內嵌）記為不可用、不重試。
 * 可在 LVGL 任務呼叫；同一本書重複呼叫自動去重。
 */
void BookStandbyCoverPrepareAsync(const char* book_path, BookFormat format, int target_w, int target_h);

/** @brief 取消進行中的待機封面預備（進待機／換書時呼叫，避免與待機流程搶 SD）。 */
void BookStandbyCoverPrepareCancel();

/** @brief 該書待機封面快取是否已就緒（本次開機預備或驗證過）。 */
bool BookStandbyCoverReady(const char* book_path);

/** @brief 載入失敗後清除就緒標記，下次開書重新預備。 */
void BookStandbyCoverInvalidateReady(const char* book_path);

/** @brief 讀取待機封面快取為 L8；須在工作任務中呼叫，失敗回傳 false。 */
bool BookStandbyCoverLoad(const char* book_path, int max_w, int max_h, RasterImage& out);
