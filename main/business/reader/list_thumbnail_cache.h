#pragma once
#include "reader_types.h"

enum class ThumbnailFit : uint8_t {
    Contain, // 等比完整顯示
    Cover,   // 置中裁切並鋪滿
};

/** @brief 從限額快取複製符合尺寸及檔案版本的縮圖；壁紙路徑 RAM 未命中時改讀 SD sidecar 並回填 RAM（僅 Contain，sidecar 未區分 fit） */
bool GetListThumbnail(const char* path, int width, int height, size_t bytes, int64_t mtime, RasterImage& out,
                      ThumbnailFit fit = ThumbnailFit::Contain);

/** @brief 查询该文件版本是否已确认没有封面，不将临时读取失败视为无封面 */
bool ListThumbnailUnavailable(const char* path, size_t bytes, int64_t mtime);

/** @brief 缓存缩略图，空图表示已确认无封面；内存不足时淘汰或跳过 */
void CacheListThumbnail(const char* path, int width, int height, size_t bytes, int64_t mtime, const RasterImage& image,
                        ThumbnailFit fit = ThumbnailFit::Contain);

/** @brief 离页、待机或文件变更时释放缩略图预取缓存 */
void ClearListThumbnailCache();
