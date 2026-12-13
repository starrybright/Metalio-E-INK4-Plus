// Host test: g++ -std=c++17 -I main tools/tests/test_image_decode_error.cc -o /tmp/test_image_decode_error && /tmp/test_image_decode_error
#include <cstdio>
#include "infra/image/image_decode_error.h"

static int g_pass = 0, g_fail = 0;
static void Check(const char* name, bool cond) {
    if (cond) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL %s\n", name);
    }
}

int main() {
    // Transient failures retry once (memory pressure on re-render,
    // storage hiccup, truncated read).
    Check("retry no_memory", ImageDecodeErrorRetryable(ImageDecodeError::kNoMemory));
    Check("retry file_io", ImageDecodeErrorRetryable(ImageDecodeError::kFileIo));
    Check("retry invalid_data", ImageDecodeErrorRetryable(ImageDecodeError::kInvalidData));
    Check("retry failed", ImageDecodeErrorRetryable(ImageDecodeError::kFailed));
    // Deterministic outcomes never retry; unsupported (WebP page) must
    // keep its honest message instead of looping.
    Check("no retry unsupported", !ImageDecodeErrorRetryable(ImageDecodeError::kUnsupported));
    Check("no retry cancelled", !ImageDecodeErrorRetryable(ImageDecodeError::kCancelled));
    Check("no retry invalid_argument", !ImageDecodeErrorRetryable(ImageDecodeError::kInvalidArgument));
    Check("no retry none", !ImageDecodeErrorRetryable(ImageDecodeError::kNone));
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail;
}
