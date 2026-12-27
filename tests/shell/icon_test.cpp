// Icons are made and read back; none is given to a window or to the notification area.

#include "shell/windows/icon.h"

#include <catch2/catch_test_macros.hpp>

#include "ui/look_tokens.h"

namespace dwso {
namespace {

TEST_CASE("An icon that is larger than a bitmap of the device can be is none") {
    D2DCanvas canvas(Renderer::Software);
    CHECK_FALSE(makeIcon(canvas, IconName::Downloading, tokens::kDark.accent, 1 << 20).is_valid());
}

}  // namespace
}  // namespace dwso
