// Host tests for wallpaper thumbnail SD sidecar header validation and paint coalescing policy.
// Build: g++ -std=c++17 -I main tools/wallpaper/test_thumb_sidecar.cc -o /tmp/test_thumb_sidecar
#include <cstdio>
#include <cstring>
#include "business/reader/thumb_sidecar.h"
#include "ui/apps/wallpaper/thumbs/wallpaper_thumb_paint_policy.h"

static int g_pass = 0;
static int g_fail = 0;

static void Check(const char* name, bool condition) {
    if (condition) {
        ++g_pass;
        std::printf("PASS: %s\n", name);
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", name);
    }
}

int main() {
    uint8_t header[kThumbSidecarHeaderSize];
    const uint64_t bytes = 193964;
    const int64_t mtime = 1765200000;
    const int req_w = 220, req_h = 300, img_w = 220, img_h = 300;
    const size_t file_size = kThumbSidecarHeaderSize + static_cast<size_t>(img_w) * img_h;
    ThumbSidecarPack(header, bytes, mtime, req_w, req_h, img_w, img_h);

    int w = 0, h = 0;
    Check("valid sidecar hits", ThumbSidecarValidate(header, sizeof(header), file_size, bytes, mtime, req_w, req_h, w, h));
    Check("valid sidecar reports image size", w == img_w && h == img_h);
    Check("smaller image than request box hits",
          ThumbSidecarValidate(header, sizeof(header), file_size, bytes, mtime, req_w, req_h, w, h));

    uint8_t bad[kThumbSidecarHeaderSize];
    std::memcpy(bad, header, sizeof(bad));
    bad[0] = 'X';
    Check("bad magic misses", !ThumbSidecarValidate(bad, sizeof(bad), file_size, bytes, mtime, req_w, req_h, w, h));

    std::memcpy(bad, header, sizeof(bad));
    ThumbSidecarPutU32(bad + 4, kThumbSidecarVersion + 1);
    Check("bad version misses", !ThumbSidecarValidate(bad, sizeof(bad), file_size, bytes, mtime, req_w, req_h, w, h));

    Check("source size mismatch misses",
          !ThumbSidecarValidate(header, sizeof(header), file_size, bytes + 1, mtime, req_w, req_h, w, h));
    Check("source mtime mismatch misses",
          !ThumbSidecarValidate(header, sizeof(header), file_size, bytes, mtime + 2, req_w, req_h, w, h));
    Check("request width mismatch misses",
          !ThumbSidecarValidate(header, sizeof(header), file_size, bytes, mtime, req_w - 2, req_h, w, h));
    Check("request height mismatch misses",
          !ThumbSidecarValidate(header, sizeof(header), file_size, bytes, mtime, req_w, req_h + 4, w, h));
    Check("truncated file misses",
          !ThumbSidecarValidate(header, sizeof(header), file_size - 1, bytes, mtime, req_w, req_h, w, h));
    Check("oversized file misses",
          !ThumbSidecarValidate(header, sizeof(header), file_size + 16, bytes, mtime, req_w, req_h, w, h));
    Check("short header misses", !ThumbSidecarValidate(header, 8, file_size, bytes, mtime, req_w, req_h, w, h));
    Check("null header misses", !ThumbSidecarValidate(nullptr, sizeof(header), file_size, bytes, mtime, req_w, req_h, w, h));

    std::memcpy(bad, header, sizeof(bad));
    ThumbSidecarPutU16(bad + 28, static_cast<uint16_t>(req_w + 1));
    Check("image wider than request box misses",
          !ThumbSidecarValidate(bad, sizeof(bad), kThumbSidecarHeaderSize + static_cast<size_t>(req_w + 1) * img_h,
                                bytes, mtime, req_w, req_h, w, h));
    std::memcpy(bad, header, sizeof(bad));
    ThumbSidecarPutU16(bad + 30, 0);
    Check("zero image height misses",
          !ThumbSidecarValidate(bad, sizeof(bad), kThumbSidecarHeaderSize, bytes, mtime, req_w, req_h, w, h));

    // Paint coalescing policy.
    Check("one dirty waits", !ThumbPaintShouldFlush(1, 0));
    Check("three dirty waits before cap", !ThumbPaintShouldFlush(3, 599));
    Check("four dirty flushes", ThumbPaintShouldFlush(4, 0));
    Check("max wait flushes", ThumbPaintShouldFlush(1, 600));
    Check("delay is debounce early", ThumbPaintNextDelayMs(0) == 200);
    Check("delay shrinks near cap", ThumbPaintNextDelayMs(500) == 100);
    Check("delay at cap is minimal", ThumbPaintNextDelayMs(600) == 1);
    Check("delay past cap is minimal", ThumbPaintNextDelayMs(5000) == 1);

    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
