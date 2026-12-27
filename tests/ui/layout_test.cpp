#include "ui/layout.h"

#include <catch2/catch_test_macros.hpp>

#include "ui/look_tokens.h"

namespace dwso {
namespace {

TEST_CASE("The regions of the default window have the sizes of the tokens") {
    const Regions r = regions({0, 0, 1120, 700}, {}, tokens::kComfortable);
    CHECK(r.menu_bar == Rect{0, 0, 1120, 40});
    CHECK(r.toolbar == Rect{0, 40, 1120, 48});
    CHECK(r.tree == Rect{0, 88, 216, 580});
    CHECK(r.tree_splitter == Rect{216, 88, 1, 580});
    CHECK(r.summary == Rect{217, 88, 903, 36});
    CHECK(r.list == Rect{217, 124, 903, 279});
    CHECK(r.lower_splitter == Rect{217, 403, 903, 1});
    CHECK(r.lower == Rect{217, 404, 903, 264});
    CHECK(r.details == Rect{217, 404, 451, 264});
    CHECK(r.details_splitter == Rect{668, 404, 1, 264});
    CHECK(r.log == Rect{669, 404, 451, 264});
    CHECK(r.status_bar == Rect{0, 668, 1120, 32});
}

TEST_CASE("In the smallest window the list keeps five rows and the lower area gives way") {
    const Regions r = regions({0, 0, 720, 512}, {}, tokens::kComfortable);
    CHECK(r.tree == Rect{0, 88, 216, 392});
    CHECK(r.summary == Rect{217, 88, 503, 36});
    // The header of 32 and five rows of 30.
    CHECK(r.list == Rect{217, 124, 503, 182});
    CHECK(r.lower == Rect{217, 307, 503, 173});
    CHECK(r.details == Rect{217, 307, 251, 173});
    CHECK(r.log == Rect{469, 307, 251, 173});
    CHECK(r.status_bar == Rect{0, 480, 720, 32});
}

}  // namespace
}  // namespace dwso
