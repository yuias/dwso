#include "shell/windows/icon.h"

#include <wil/com.h>
#include <wil/result.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <vector>

namespace dwso {

std::vector<uint32_t> iconPixels(D2DCanvas& canvas, IconName name, const Color& color, int pixels) {
    const auto side = static_cast<UINT>(pixels);
    const wil::com_ptr<ID2D1Bitmap1> target = canvas.createBitmap(side, side);
    // The targets of the canvas keep no alpha. White on black gives how much of each pixel the lines cover.
    canvas.beginDraw(target.get(), USER_DEFAULT_SCREEN_DPI, {.r = 0, .g = 0, .b = 0, .a = 1});
    const auto length = static_cast<float>(pixels);
    canvas.drawIcon(iconOf(name), {.x = 0, .y = 0, .width = length, .height = length},
                    {.r = 1, .g = 1, .b = 1, .a = 1});
    if (canvas.endDraw() != FrameResult::Shown) return {};
    std::vector<uint32_t> result = canvas.readPixels(target.get());

    const auto to_byte = [](float channel) { return static_cast<uint32_t>(std::lround(channel * 255)); };
    const uint32_t rgb = to_byte(color.r) << 16 | to_byte(color.g) << 8 | to_byte(color.b);
    std::ranges::transform(result, result.begin(), [rgb](uint32_t pixel) { return (pixel & 0xFF) << 24 | rgb; });
    return result;
}

wil::unique_hicon makeIcon(D2DCanvas& canvas, IconName name, const Color& color, int pixels) {
    try {
        const std::vector<uint32_t> picture = iconPixels(canvas, name, color, pixels);
        if (picture.empty()) return {};

        BITMAPINFO format{};
        format.bmiHeader.biSize = sizeof(format.bmiHeader);
        format.bmiHeader.biWidth = pixels;
        format.bmiHeader.biHeight = -pixels;  // from the top
        format.bmiHeader.biPlanes = 1;
        format.bmiHeader.biBitCount = 32;
        format.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        const wil::unique_hbitmap colour(::CreateDIBSection(nullptr, &format, DIB_RGB_COLORS, &bits, nullptr, 0));
        const auto side = static_cast<size_t>(pixels);
        // With an alpha channel the mask says nothing. Its rows are padded to 16 bits.
        const std::vector<std::byte> clear((side + 15) / 16 * 2 * side);
        const wil::unique_hbitmap mask(::CreateBitmap(pixels, pixels, 1, 1, clear.data()));
        if (!colour || !mask) return {};

        // Icons take colours that are not multiplied by their alpha, as the picture has them.
        std::ranges::copy(picture, static_cast<uint32_t*>(bits));

        ICONINFO info{};
        info.fIcon = TRUE;
        info.hbmMask = mask.get();
        info.hbmColor = colour.get();
        return wil::unique_hicon(::CreateIconIndirect(&info));  // which copies both bitmaps
    } catch (const std::exception&) {
        return {};
    }
}

}  // namespace dwso
