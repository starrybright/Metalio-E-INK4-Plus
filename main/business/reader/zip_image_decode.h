#pragma once

#include <atomic>
#include "zip_reader.h"
#include "infra/image/image_decode.h"

/**
 * @brief 从 ZIP 条目流式解码 JPEG 或 PNG，保留受限缓冲回退及取消处理。
 * @note 负责条目的打开、重开和关闭，不接管 ZIP 文件生命周期。
 * @param error 可选失败分类：未知魔数/不支持的压缩方式为 kUnsupported，
 *              内存、读取与取消各自区分，供上层决定重试与提示文案。
 */
bool DecodeZipEntryImageToL8(ZipReader& zip, const char* entry_name, int max_w, int max_h, RasterImage& out,
                             const std::atomic<bool>* abort = nullptr, ImageDecodeError* error = nullptr);
