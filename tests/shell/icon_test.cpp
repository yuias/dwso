// Icons are made or loaded and read back; none is given to a window or to the notification area.

#include "shell/windows/icon.h"

#include <wil/resource.h>

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <filesystem>

#include "icon_picture.h"
#include "ui/look_tokens.h"

namespace dwso {
namespace {

TEST_CASE("An icon that is larger than a bitmap of the device can be is none") {
    D2DCanvas canvas(Renderer::Software);
    CHECK_FALSE(makeIcon(canvas, IconName::Downloading, tokens::kDark.accent, 1 << 20).is_valid());
}

TEST_CASE("The icon file of the programs has its symbol in the accent colour on a transparent ground") {
    const std::filesystem::path file = DWSO_ICON_FILE;
    for (const int side : {16, 32, 256}) {
        CAPTURE(side);
        const wil::unique_hicon icon(
                static_cast<HICON>(::LoadImageW(nullptr, file.c_str(), IMAGE_ICON, side, side, LR_LOADFROMFILE)));
        REQUIRE(icon.is_valid());
        const IconPicture picture = pictureOf(icon.get());
        CHECK(picture.width == side);
        CHECK((picture.centre & 0x00FFFFFF) == (opaque(tokens::kLight.accent) & 0x00FFFFFF));
        // In the small sizes the shaft of the arrow covers only a part of the pixel.
        CHECK(picture.centre >> 24 > 0x80);
        CHECK(picture.corner >> 24 == 0);
    }
}

}  // namespace
}  // namespace dwso
