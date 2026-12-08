#pragma once

#include <cstddef>
#include <cstdint>

// 壁纸缩略图 SD 持久缓存（sidecar）檔頭：固定 32 bytes，小端序逐欄序列化。
// 佈局：magic "MLT1" | version u32 | src_bytes u64 | src_mtime i64 |
//       req_w u16 | req_h u16 | img_w u16 | img_h u16，其後接 img_w*img_h 個 L8 像素。
constexpr size_t kThumbSidecarHeaderSize = 32;
constexpr uint32_t kThumbSidecarVersion = 1;

inline void ThumbSidecarPutU16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}

inline void ThumbSidecarPutU32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

inline void ThumbSidecarPutU64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>(v >> (8 * i));
    }
}

inline uint16_t ThumbSidecarGetU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

inline uint32_t ThumbSidecarGetU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline uint64_t ThumbSidecarGetU64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) {
        v = (v << 8) | p[i];
    }
    return v;
}

/** @brief 將來源版本與尺寸寫入 32 bytes 檔頭緩衝。 */
inline void ThumbSidecarPack(uint8_t* header, uint64_t src_bytes, int64_t src_mtime, int req_w, int req_h, int img_w,
                             int img_h) {
    header[0] = 'M';
    header[1] = 'L';
    header[2] = 'T';
    header[3] = '1';
    ThumbSidecarPutU32(header + 4, kThumbSidecarVersion);
    ThumbSidecarPutU64(header + 8, src_bytes);
    ThumbSidecarPutU64(header + 16, static_cast<uint64_t>(src_mtime));
    ThumbSidecarPutU16(header + 24, static_cast<uint16_t>(req_w));
    ThumbSidecarPutU16(header + 26, static_cast<uint16_t>(req_h));
    ThumbSidecarPutU16(header + 28, static_cast<uint16_t>(img_w));
    ThumbSidecarPutU16(header + 30, static_cast<uint16_t>(img_h));
}

/**
 * @brief 驗證 sidecar 檔頭與檔案長度是否與目前來源版本及請求尺寸相符。
 * @return 相符時回 true 並寫出實際圖寬高；任何不符（magic/版本/大小/mtime/尺寸/長度損壞）回 false 視為 miss。
 */
inline bool ThumbSidecarValidate(const uint8_t* header, size_t header_len, size_t file_size, uint64_t src_bytes,
                                 int64_t src_mtime, int req_w, int req_h, int& img_w_out, int& img_h_out) {
    if (header == nullptr || header_len < kThumbSidecarHeaderSize) {
        return false;
    }
    if (header[0] != 'M' || header[1] != 'L' || header[2] != 'T' || header[3] != '1') {
        return false;
    }
    if (ThumbSidecarGetU32(header + 4) != kThumbSidecarVersion) {
        return false;
    }
    if (ThumbSidecarGetU64(header + 8) != src_bytes) {
        return false;
    }
    if (static_cast<int64_t>(ThumbSidecarGetU64(header + 16)) != src_mtime) {
        return false;
    }
    if (ThumbSidecarGetU16(header + 24) != static_cast<uint16_t>(req_w) ||
        ThumbSidecarGetU16(header + 26) != static_cast<uint16_t>(req_h)) {
        return false;
    }
    const int img_w = ThumbSidecarGetU16(header + 28);
    const int img_h = ThumbSidecarGetU16(header + 30);
    if (img_w <= 0 || img_h <= 0 || img_w > req_w || img_h > req_h) {
        return false;
    }
    if (file_size != kThumbSidecarHeaderSize + static_cast<size_t>(img_w) * static_cast<size_t>(img_h)) {
        return false;
    }
    img_w_out = img_w;
    img_h_out = img_h;
    return true;
}
