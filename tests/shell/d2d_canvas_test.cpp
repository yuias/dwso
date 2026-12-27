#include "shell/windows/d2d_canvas.h"

#include <wil/resource.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "shell/windows/dwrite_text.h"
#include "ui/look_icons.h"

namespace dwso {
namespace {

constexpr Color kBlack{.r = 0, .g = 0, .b = 0};
constexpr Color kRed{.r = 1, .g = 0, .b = 0};
constexpr Color kWhite{.r = 1, .g = 1, .b = 1};
constexpr uint32_t kBlackPixel = 0xFF000000;
constexpr uint32_t kRedPixel = 0xFFFF0000;

constexpr UINT kWidth = 80;
constexpr UINT kHeight = 64;

struct Picture {
    std::vector<uint32_t> pixels;

    uint32_t at(int x, int y) const { return pixels.at(static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)); }
};

// Draws on black into a bitmap of kWidth by kHeight pixels.
template <typename Content>
Picture drawPicture(D2DCanvas& canvas, float dpi, Content content) {
    const wil::com_ptr<ID2D1Bitmap1> bitmap = canvas.createBitmap(kWidth, kHeight);
    canvas.beginDraw(bitmap.get(), dpi, kBlack);
    content();
    canvas.endDraw();
    return {canvas.readPixels(bitmap.get())};
}

TEST_CASE("Only the errors of a lost device say that it is lost") {
    CHECK(isDeviceLost(D2DERR_RECREATE_TARGET));
    CHECK(isDeviceLost(DXGI_ERROR_DEVICE_REMOVED));
    CHECK(isDeviceLost(DXGI_ERROR_DEVICE_RESET));
    CHECK_FALSE(isDeviceLost(E_OUTOFMEMORY));
}

TEST_CASE("A fill is drawn inside the clip and nowhere else") {
    D2DCanvas canvas(Renderer::Software);
    const Picture picture = drawPicture(canvas, 96, [&] {
        canvas.pushClip({.x = 0, .y = 0, .width = 10, .height = 20});
        canvas.fillRect({.x = 5, .y = 5, .width = 10, .height = 10}, kRed);
        canvas.popClip();
        canvas.fillRect({.x = 30, .y = 30, .width = 2, .height = 2}, kRed);
    });
    CHECK(picture.at(7, 7) == kRedPixel);
    CHECK(picture.at(12, 7) == kBlackPixel);  // filled, but clipped
    CHECK(picture.at(2, 2) == kBlackPixel);
    CHECK(picture.at(30, 30) == kRedPixel);  // after the clip was removed
}

TEST_CASE("The edges of a fill lie on device pixels") {
    D2DCanvas canvas(Renderer::Software);
    // At 150 % the edges are at 4.5, 7.5, 18 and 21 pixels.
    const Picture picture =
            drawPicture(canvas, 144, [&] { canvas.fillRect({.x = 3, .y = 5, .width = 9, .height = 9}, kRed); });
    CHECK(picture.at(4, 10) == kBlackPixel);
    CHECK(picture.at(5, 8) == kRedPixel);
    CHECK(picture.at(17, 20) == kRedPixel);
    CHECK(picture.at(18, 20) == kBlackPixel);
    CHECK(picture.at(10, 7) == kBlackPixel);
    CHECK(picture.at(10, 21) == kBlackPixel);
}

TEST_CASE("A thin fill has the same thickness wherever it is") {
    D2DCanvas canvas(Renderer::Software);
    // At 150 % a line of 1 is 1.5 pixels thick, which gives 1, and one of 2 is 3 pixels.
    for (const float position : {10.0F, 11.0F, 12.0F, 13.0F}) {
        CAPTURE(position);
        const Picture picture = drawPicture(canvas, 144, [&] {
            canvas.fillRect({.x = position, .y = 2, .width = 1, .height = 10}, kRed);
            canvas.fillRect({.x = 30, .y = position, .width = 10, .height = 2}, kRed);
        });
        int caret = 0;
        for (int x = 0; x < 40; ++x) caret += picture.at(x, 10) == kRedPixel ? 1 : 0;
        int underline = 0;
        for (int y = 0; y < static_cast<int>(kHeight); ++y) underline += picture.at(50, y) == kRedPixel ? 1 : 0;
        CHECK(caret == 1);
        CHECK(underline == 3);
    }
}

TEST_CASE("A line at the edge of a clip is not cut") {
    D2DCanvas canvas(Renderer::Software);
    // The carets of a field that is scrolled to the start of its text, and to the end.
    const Picture picture = drawPicture(canvas, 144, [&] {
        canvas.pushClip({.x = 2, .y = 0, .width = 20, .height = 20});
        canvas.fillRect({.x = 2, .y = 2, .width = 1, .height = 10}, kRed);
        canvas.fillRect({.x = 21, .y = 2, .width = 1, .height = 10}, kRed);
        canvas.popClip();
    });
    // The clip covers the pixels 3 to 32.
    CHECK(picture.at(3, 10) == kRedPixel);
    CHECK(picture.at(32, 10) == kRedPixel);
}

TEST_CASE("The line of a rounded stroke lies inside the rectangle, on whole pixels") {
    struct Case {
        float dpi;
        float width;
        int left;
        int top;
        int right;  // one past the rectangle, as bottom
        int bottom;
        int line;
    };
    D2DCanvas canvas(Renderer::Software);
    for (const Case& expected : {Case{96, 1, 3, 5, 43, 33, 1}, Case{96, 2, 3, 5, 43, 33, 2},
                                 Case{144, 1, 5, 8, 65, 50, 1}, Case{144, 2, 5, 8, 65, 50, 3}}) {
        CAPTURE(expected.dpi, expected.width);
        const Picture picture = drawPicture(canvas, expected.dpi, [&] {
            canvas.strokeRect({.x = 3, .y = 5, .width = 40, .height = 28}, kRed, expected.width, 4);
        });
        const int x = (expected.left + expected.right) / 2;
        const int y = (expected.top + expected.bottom) / 2;
        // For each side: outside, the outermost and the innermost row of the line, inside.
        CHECK(picture.at(x, expected.top - 1) == kBlackPixel);
        CHECK(picture.at(x, expected.top) == kRedPixel);
        CHECK(picture.at(x, expected.top + expected.line - 1) == kRedPixel);
        CHECK(picture.at(x, expected.top + expected.line) == kBlackPixel);
        CHECK(picture.at(x, expected.bottom) == kBlackPixel);
        CHECK(picture.at(x, expected.bottom - 1) == kRedPixel);
        CHECK(picture.at(x, expected.bottom - expected.line) == kRedPixel);
        CHECK(picture.at(x, expected.bottom - expected.line - 1) == kBlackPixel);
        CHECK(picture.at(expected.left - 1, y) == kBlackPixel);
        CHECK(picture.at(expected.left, y) == kRedPixel);
        CHECK(picture.at(expected.left + expected.line - 1, y) == kRedPixel);
        CHECK(picture.at(expected.left + expected.line, y) == kBlackPixel);
        CHECK(picture.at(expected.right, y) == kBlackPixel);
        CHECK(picture.at(expected.right - 1, y) == kRedPixel);
        CHECK(picture.at(expected.right - expected.line, y) == kRedPixel);
        CHECK(picture.at(expected.right - expected.line - 1, y) == kBlackPixel);
        CHECK(picture.at(expected.left, expected.top) == kBlackPixel);  // the corner is rounded off
    }
}

TEST_CASE("A colour with alpha is blended") {
    D2DCanvas canvas(Renderer::Software);
    const Picture picture = drawPicture(canvas, 96, [&] {
        canvas.fillRect({.x = 0, .y = 0, .width = 10, .height = 10}, {.r = 1, .g = 1, .b = 1, .a = 0.2F});
    });
    CHECK(picture.at(5, 5) == 0xFF333333);
}

TEST_CASE("Text is drawn in its colour, and emoji in their own") {
    D2DCanvas canvas(Renderer::Software);
    DWriteTextSystem text;
    const auto count = [&](std::string_view shown, auto matches) {
        const std::unique_ptr<TextLayout> layout = text.createLayout(shown, {.size = 32});
        const Picture picture = drawPicture(canvas, 96, [&] { canvas.drawText(*layout, {.x = 4, .y = 4}, kWhite); });
        return std::ranges::count_if(picture.pixels, matches);
    };
    const auto white = [](uint32_t pixel) { return pixel == 0xFFFFFFFF; };
    const auto red = [](uint32_t pixel) {
        return ((pixel >> 16) & 0xFF) > 150 && ((pixel >> 8) & 0xFF) < 100 && (pixel & 0xFF) < 100;
    };
    CHECK(count("H", white) > 0);
    CHECK(count("\u2764\uFE0F", red) > 50);
}

TEST_CASE("A keycap is drawn as the emoji") {
    D2DCanvas canvas(Renderer::Software);
    DWriteTextSystem text;
    // Without the fringes of ClearType, only an emoji has colours.
    canvas.context()->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    const std::unique_ptr<TextLayout> layout = text.createLayout("1\uFE0F\u20E3", {.size = 32});
    const Picture picture = drawPicture(canvas, 96, [&] { canvas.drawText(*layout, {.x = 4, .y = 4}, kWhite); });
    const auto coloured = [](uint32_t pixel) {
        const auto [low, high] = std::minmax({(pixel >> 16) & 0xFF, (pixel >> 8) & 0xFF, pixel & 0xFF});
        return high - low > 60;
    };
    CHECK(std::ranges::count_if(picture.pixels, coloured) > 50);
}

TEST_CASE("An icon colours pixels only inside its rectangle") {
    D2DCanvas canvas(Renderer::Software);
    constexpr Rect kIcon{.x = 8, .y = 6, .width = 16, .height = 16};
    const Picture picture = drawPicture(canvas, 144, [&] {
        canvas.drawIcon(iconOf(IconName::Delete), kIcon, kWhite);
        canvas.fillRect({.x = 30, .y = 6, .width = 4, .height = 4}, kRed);
    });
    int inside = 0;
    int outside = 0;
    for (int y = 0; y < static_cast<int>(kHeight); ++y) {
        // The fill that follows the icon is left out; it shows that the transform of the icon is gone.
        for (int x = 0; x < 45; ++x) {
            if (picture.at(x, y) == kBlackPixel) continue;
            // At 150 % the rectangle covers the pixels 12 to 35 and 9 to 32.
            (x >= 12 && x < 36 && y >= 9 && y < 33 ? inside : outside) += 1;
        }
    }
    CHECK(inside > 40);
    CHECK(outside == 0);
    CHECK(picture.at(45, 9) == kRedPixel);
}

TEST_CASE("The dashes of an outline are twice as long as its gaps") {
    D2DCanvas canvas(Renderer::Software);
    const Picture picture =
            drawPicture(canvas, 96, [&] { canvas.dashRect({.x = 4, .y = 4, .width = 40, .height = 30}, kRed, 2); });
    // The line starts in the middle of the left side, at 5, so dashes of 4 and gaps of 2 begin there.
    std::string row;
    for (int x = 5; x < 23; ++x) row += picture.at(x, 4) == kRedPixel ? '#' : '.';
    CHECK(row == "####..####..####..");
    CHECK(picture.at(20, 7) == kBlackPixel);  // inside the outline
}

TEST_CASE("A shadow is darkest at the edge of its rectangle and gone at the blur distance") {
    D2DCanvas canvas(Renderer::Software);
    const Picture picture = drawPicture(canvas, 96, [&] {
        canvas.fillRect({.x = 0, .y = 0, .width = kWidth, .height = kHeight}, kWhite);
        canvas.dropShadow({.x = 20, .y = 20, .width = 20, .height = 20}, 4,
                          {.blur = 12, .color = {.r = 0, .g = 0, .b = 0, .a = 0.5F}});
    });
    const auto darkness = [&](int x) { return 255 - static_cast<int>(picture.at(x, 30) & 0xFF); };
    // Outwards from the right edge, which is at 40.
    for (int x = 41; x < 52; ++x) {
        CAPTURE(x);
        CHECK(darkness(x) <= darkness(x - 1));
    }
    CHECK(darkness(40) > 40);
    CHECK(darkness(46) > 0);
    CHECK(darkness(52) == 0);
    CHECK(darkness(7) == 0);
}

TEST_CASE("The strong prefix of a text has its own colour") {
    D2DCanvas canvas(Renderer::Software);
    DWriteTextSystem text;
    canvas.context()->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    const std::unique_ptr<TextLayout> layout = text.createLayout("HH", {.size = 32, .strong_prefix = 1});
    const auto split = static_cast<int>(layout->caretX(1)) + 4;
    const Picture coloured = drawPicture(canvas, 96, [&] { canvas.drawText(*layout, {.x = 4, .y = 4}, kWhite, kRed); });
    const Picture plain = drawPicture(canvas, 96, [&] { canvas.drawText(*layout, {.x = 4, .y = 4}, kWhite); });
    const auto count = [&](const Picture& picture, uint32_t colour, int from, int to) {
        int found = 0;
        for (int y = 0; y < static_cast<int>(kHeight); ++y) {
            for (int x = from; x < to; ++x) found += picture.at(x, y) == colour ? 1 : 0;
        }
        return found;
    };
    CHECK(count(coloured, kRedPixel, 0, split) > 0);
    CHECK(count(coloured, 0xFFFFFFFF, 0, split) == 0);
    CHECK(count(coloured, 0xFFFFFFFF, split, kWidth) > 0);
    CHECK(count(coloured, kRedPixel, split, kWidth) == 0);
    // The colour does not stay with the layout.
    CHECK(count(plain, kRedPixel, 0, kWidth) == 0);
}

TEST_CASE("The digits of the log are in the middle of their line") {
    D2DCanvas canvas(Renderer::Software);
    DWriteTextSystem text;
    // Consolas has a line gap, with which its digits lie above the middle.
    const std::unique_ptr<TextLayout> layout = text.createLayout("0", {.font = FontRole::Log, .size = 40});
    const Picture picture = drawPicture(canvas, 96, [&] { canvas.drawText(*layout, {.x = 4, .y = 4}, kWhite); });
    int top = static_cast<int>(kHeight);
    int bottom = 0;
    for (int y = 0; y < static_cast<int>(kHeight); ++y) {
        for (int x = 0; x < static_cast<int>(kWidth); ++x) {
            if (picture.at(x, y) == kBlackPixel) continue;
            top = std::min(top, y);
            bottom = std::max(bottom, y + 1);
        }
    }
    CHECK(std::abs(static_cast<float>(top + bottom) / 2 - (4 + layout->height() / 2)) <= 1);
}

TEST_CASE("Text in a family that is not installed is still drawn") {
    D2DCanvas canvas(Renderer::Software);
    DWriteTextSystem text;
    CHECK(text.setFonts({.interface_family = "dwso no such font"}) == std::vector<std::string>{"dwso no such font"});
    const std::unique_ptr<TextLayout> layout = text.createLayout("H", {.size = 32});
    const Picture picture = drawPicture(canvas, 96, [&] { canvas.drawText(*layout, {.x = 4, .y = 4}, kWhite); });
    CHECK(std::ranges::count(picture.pixels, uint32_t{0xFFFFFFFF}) > 0);
}

TEST_CASE("A swap chain takes frames") {
    // Never shown, so the test does not change what is on the screen.
    const wil::unique_hwnd window(
            ::CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, kWidth, kHeight, nullptr, nullptr, nullptr, nullptr));
    REQUIRE(window);
    D2DCanvas canvas(Renderer::Software);
    SwapChain chain(canvas, window.get(), kWidth, kHeight);
    // More frames than the chain has buffers.
    for (const auto& [color, pixel] :
         {std::pair{kRed, kRedPixel}, std::pair{kBlack, kBlackPixel}, std::pair{kWhite, uint32_t{0xFFFFFFFF}}}) {
        canvas.beginDraw(chain.backBuffer(), 96, color);
        canvas.endDraw();
        const std::vector<uint32_t> pixels = canvas.readPixels(chain.backBuffer());
        CHECK(pixels.size() == size_t{kWidth} * kHeight);
        CHECK(pixels.front() == pixel);
        CHECK(pixels.back() == pixel);
        chain.present();
    }

    chain.resize(canvas, 2 * kWidth, kHeight / 2);
    canvas.beginDraw(chain.backBuffer(), 96, kRed);
    canvas.endDraw();
    const std::vector<uint32_t> pixels = canvas.readPixels(chain.backBuffer());
    CHECK(pixels.size() == size_t{2 * kWidth} * (kHeight / 2));
    CHECK(pixels.back() == kRedPixel);
    chain.present();
}

}  // namespace
}  // namespace dwso
