#pragma once

#include <cstdint>
#include <memory>
#include <vector>
#include <utility>
#include <lvgl.h>

// Default-init allocator: resize(n) / PixelBuffer(n) leave bytes
// uninitialized instead of zero-filling. Every resize call site must
// overwrite all bytes (or use assign(n, value) when a fill is wanted);
// the page-image transform/unpack/decode paths fill every pixel, and
// the zero fill they used to pay was pure waste (multi-MB per flip).
template <typename T>
struct DefaultInitAllocator : std::allocator<T> {
    using std::allocator<T>::allocator;
    template <typename U>
    struct rebind {
        using other = DefaultInitAllocator<U>;
    };
    template <typename U, typename... Args>
    void construct(U* ptr, Args&&... args) {
        ::new (static_cast<void*>(ptr)) U(std::forward<Args>(args)...);
    }
    void construct(T* ptr) {
        ::new (static_cast<void*>(ptr)) T;
    }
};

// 拥有L8灰度像素的共享图像值；LVGL描述符由BindDsc绑定。
struct RasterImage {
    using PixelBuffer = std::vector<uint8_t, DefaultInitAllocator<uint8_t>>;
    lv_image_dsc_t dsc{};  // 借用当前对象像素的界面描述符
    PixelBuffer pixels;    // 拥有像素；dsc.data 指向此处
    uint16_t width = 0;           // 像素宽度
    uint16_t height = 0;          // 像素高度

    RasterImage() = default;
    RasterImage(const RasterImage& other) : pixels(other.pixels), width(other.width), height(other.height) {
        BindDsc();
    }
    RasterImage(RasterImage&& other) noexcept
        : pixels(std::move(other.pixels)), width(other.width), height(other.height) {
        BindDsc();
        other.Reset();
    }
    RasterImage& operator=(const RasterImage& other) {
        if (this != &other) {
            pixels = other.pixels;
            width = other.width;
            height = other.height;
            BindDsc();
        }
        return *this;
    }
    RasterImage& operator=(RasterImage&& other) noexcept {
        if (this != &other) {
            pixels = std::move(other.pixels);
            width = other.width;
            height = other.height;
            BindDsc();
            other.Reset();
        }
        return *this;
    }

    bool empty() const {
        return pixels.empty() || width == 0 || height == 0;
    }

    // Free pixel storage outright (capacity included), unlike Reset().
    void ReleasePixels() {
        PixelBuffer().swap(pixels);
        width = 0;
        height = 0;
        dsc = {};
    }

    void Reset() {
        pixels.clear();
        width = 0;
        height = 0;
        dsc = {};
    }

    void BindDsc() {
        if (empty()) {
            dsc = {};
            return;
        }
        dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        dsc.header.cf = LV_COLOR_FORMAT_L8;
        dsc.header.flags = 0;
        dsc.header.w = width;
        dsc.header.h = height;
        dsc.header.stride = width;
        dsc.data_size = pixels.size();
        dsc.data = pixels.data();
    }
};
