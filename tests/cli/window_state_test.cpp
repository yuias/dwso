#include "cli/window_state.h"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "support/temp_dir.h"
#include "ui/layout.h"
#include "ui/view/list.h"

namespace dwso {
namespace {

struct Files {
    testing::TempDir dir;
    std::filesystem::path file = dir.path() / kWindowStateFile;
    std::vector<std::string> log;

    void write(std::string_view text) const { std::ofstream(file, std::ios::binary) << text; }

    WindowStateFile load() {
        return loadWindowState(file, [this](std::string line) { log.push_back(std::move(line)); });
    }
};

TEST_CASE("A state that was saved is read back") {
    Files f;
    const WindowStateFile state{
            .width = 900,
            .height = 610,
            .maximised = true,
            .layout = {
                    .panes = {.tree_width = 240.0F,
                              .lower_height = 180.0F,
                              .details_share = 0.25F,
                              .details = false,
                              .log = true},
                    .columns = {.name = 300.0F, .widths = {80.0F, 90.0F, std::nullopt, 70.0F, 75.0F, 85.0F, 60.0F}}}};

    REQUIRE(saveWindowState(f.file, state).has_value());

    CHECK(f.load() == state);
    CHECK(f.log.empty());
}

TEST_CASE("A missing file gives the defaults and no line in the log") {
    Files f;
    CHECK(f.load() == WindowStateFile{});
    CHECK(f.log.empty());
}

TEST_CASE("A file that cannot be parsed gives the defaults and a line in the log") {
    Files f;
    f.write(R"({"width": 900, "height": "tall"})");
    CHECK(f.load() == WindowStateFile{});
    CHECK(f.log.size() == 1);
}

TEST_CASE("A missing key has its default, and an unknown one is passed over") {
    Files f;
    f.write(R"({"width": 800, "from_a_later_version": [1]})");
    CHECK(f.load() == WindowStateFile{.width = 800});
}

TEST_CASE("A value out of range is moved into it") {
    Files f;
    f.write(R"({"width": 90000, "height": -5, "tree_width": -5, "lower_height": -5, "details_share": 7,
                "name_column": -5, "columns": [90000, -5, null, null, null, null, null]})");

    const WindowStateFile state = f.load();

    CHECK(state.width == 16384);
    CHECK(state.height == tokens::kComfortable.window_min_height);
    CHECK(state.layout.panes.tree_width == kTreeMinWidth);
    CHECK(state.layout.panes.lower_height == 0.0F);
    CHECK(state.layout.panes.details_share == 1);
    CHECK(state.layout.columns.name == kNameMinWidth);
    CHECK(state.layout.columns.widths[0] == 16384.0F);
    CHECK(state.layout.columns.widths[1] == kColumnMinWidth);
}

}  // namespace
}  // namespace dwso
