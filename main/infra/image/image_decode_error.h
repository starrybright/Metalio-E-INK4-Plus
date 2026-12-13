#pragma once

#include <cstdint>

// Pure classification shared by decoders and the reader UI; host-testable
// (tools/tests/test_image_decode_error.cc). Keeping kUnsupported distinct
// from transient failures matters: a CBZ page that merely ran out of
// memory or hit a read error must not be reported as an unsupported
// format (2026-12-13 first-page incident: page 1 displayed, then the
// structure-complete re-render re-decoded under memory pressure and the
// failure was misreported as "unsupported format").
enum class ImageDecodeError : uint8_t {
    kNone = 0,             // 解码成功
    kInvalidData = 1,      // 数据损坏或不完整
    kUnsupported = 2,      // 格式、编码或尺寸不支持
    kNoMemory = 3,         // 内存分配失败或超出解码预算
    kFileIo = 4,           // 文件打开或读取失败
    kCancelled = 5,        // 调用方取消
    kInvalidArgument = 6,  // 解码参数无效
    kFailed = 7,           // 解码器未细分的失败
};

// Transient failures worth one retry of the current page: memory pressure
// (after evicting optional caches), storage hiccups, and truncated reads
// can all clear on a second attempt. Unsupported formats (WebP etc.),
// cancellation, and bad arguments will fail identically, so no retry.
inline bool ImageDecodeErrorRetryable(ImageDecodeError error) {
    return error == ImageDecodeError::kNoMemory || error == ImageDecodeError::kFileIo ||
           error == ImageDecodeError::kInvalidData || error == ImageDecodeError::kFailed;
}
