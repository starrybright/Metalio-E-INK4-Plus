#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

/** @brief 将 L8 图片灰度按固定 5 级（gamma 2.0）压暗，保持黑白端点 */
// 逐像素乘除改查表：整页圖每幀合成走 0.66M 像素，LUT 省 CPU 且結果逐值相同。
inline uint8_t DarkenImagePixel(uint8_t value) {
    static constexpr std::array<uint8_t, 256> kLut = [] {
        std::array<uint8_t, 256> lut{};
        for (size_t i = 0; i < lut.size(); ++i) {
            lut[i] = static_cast<uint8_t>((i * i + 127) / 255);
        }
        return lut;
    }();
    return kLut[value];
}
