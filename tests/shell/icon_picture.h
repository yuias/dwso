#ifndef DWSO_TESTS_SHELL_ICON_PICTURE_H_
#define DWSO_TESTS_SHELL_ICON_PICTURE_H_

#include <windows.h>

#include <wil/resource.h>

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "ui/geometry.h"

namespace dwso {

// The width of an icon and the pixels at its centre and in its upper left corner, as 0xAARRGGBB.
struct IconPicture {
    LONG width = 0;
    uint32_t centre = 0;
    uint32_t corner = 0;
};

inline IconPicture pictureOf(HICON icon) {
    ICONINFO info{};
    REQUIRE(::GetIconInfo(icon, &info) != FALSE);
    // Copies, which are the caller's.
    const wil::unique_hbitmap colour(info.hbmColor);
    const wil::unique_hbitmap mask(info.hbmMask);
    BITMAP bitmap{};
    REQUIRE(::GetObjectW(colour.get(), sizeof(bitmap), &bitmap) != 0);
    const LONG width = bitmap.bmWidth;
    const LONG height = bitmap.bmHeight;
    BITMAPINFO format{};
    format.bmiHeader.biSize = sizeof(format.bmiHeader);
    format.bmiHeader.biWidth = width;
    format.bmiHeader.biHeight = -height;  // from the top
    format.bmiHeader.biPlanes = 1;
    format.bmiHeader.biBitCount = 32;
    format.bmiHeader.biCompression = BI_RGB;
    std::vector<uint32_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height));
    const wil::unique_hdc context(::CreateCompatibleDC(nullptr));
    REQUIRE(::GetDIBits(context.get(), colour.get(), 0, static_cast<UINT>(height), pixels.data(), &format,
                        DIB_RGB_COLORS) == height);
    return {.width = width,
            .centre = pixels[static_cast<size_t>(height / 2 * width + width / 2)],
            .corner = pixels.front()};
}

inline uint32_t opaque(const Color& color) {
    const auto byte = [](float channel) { return static_cast<uint32_t>(std::lround(channel * 255)); };
    return 0xFF000000 | byte(color.r) << 16 | byte(color.g) << 8 | byte(color.b);
}

}  // namespace dwso

#endif  // DWSO_TESTS_SHELL_ICON_PICTURE_H_
