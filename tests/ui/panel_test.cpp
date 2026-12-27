#include "ui/panel.h"

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

TEST_CASE("The highlight of a panel goes round and leaves out what is off") {
    Panel panel{.lines = {{.label = "one"},
                          {.label = "off", .enabled = false},
                          {.enabled = false, .separator = true},
                          {.label = "two"}},
                .highlight = 0};
    CHECK(stepPanel(panel, Key::Down));
    CHECK(panel.highlight == 3);
    CHECK(stepPanel(panel, Key::Down));
    CHECK(panel.highlight == 0);
}

}  // namespace
}  // namespace dwso
