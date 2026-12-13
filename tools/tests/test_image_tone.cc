// Host test: g++ -std=c++17 -I main tools/tests/test_image_tone.cc -o /tmp/test_image_tone && /tmp/test_image_tone
#include <cstdio>
#include "infra/image/image_tone.h"

int main() {
    int fail = 0;
    for (int v = 0; v < 256; ++v) {
        const auto expected = static_cast<uint8_t>((unsigned(v) * v + 127) / 255);
        if (DarkenImagePixel(static_cast<uint8_t>(v)) != expected) {
            std::printf("FAIL v=%d\n", v);
            ++fail;
        }
    }
    if (DarkenImagePixel(0) != 0 || DarkenImagePixel(255) != 255) {
        std::printf("FAIL endpoints\n");
        ++fail;
    }
    std::printf("%s\n", fail ? "FAIL" : "PASS 256/256");
    return fail ? 1 : 0;
}
