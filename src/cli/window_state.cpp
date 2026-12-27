#include "cli/window_state.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>

#include <glaze/glaze.hpp>

#include "base/file.h"
#include "model/json.h"
#include "ui/layout.h"
#include "ui/view/list.h"

namespace dwso {
namespace window_state_wire {

// The keys of the file, with what a missing one stands for.
struct File {
    float width = tokens::kComfortable.page_width;
    float height = tokens::kComfortable.page_height;
    bool maximised = false;
    std::optional<float> tree_width{};
    std::optional<float> lower_height{};
    float details_share = Panes{}.details_share;
    bool details = true;
    bool log = true;
    std::optional<float> name_column{};
    std::array<std::optional<float>, kColumnCount - 1> columns{};
};

}  // namespace window_state_wire

namespace {

// No monitor gets near it, and it keeps a slip such as a digit too much from making a pane unusable.
constexpr float kMaxExtent = 16384;

constexpr json::Options kRead = [] {
    json::Options options{};
    options.null_terminated = false;
    options.error_on_unknown_keys = false;
    return options;
}();

float within(float value, float least, float most, float fallback) {
    return std::isfinite(value) ? std::clamp(value, least, most) : fallback;
}

WindowStateFile clamped(WindowStateFile state) {
    const WindowStateFile defaults;
    const tokens::Sizes& sizes = tokens::kComfortable;
    state.width = within(state.width, sizes.window_min_width, kMaxExtent, defaults.width);
    state.height = within(state.height, sizes.window_min_height, kMaxExtent, defaults.height);
    Panes& panes = state.layout.panes;
    if (panes.tree_width) panes.tree_width = within(*panes.tree_width, kTreeMinWidth, kMaxExtent, kTreeMinWidth);
    if (panes.lower_height) panes.lower_height = within(*panes.lower_height, 0, kMaxExtent, 0);
    panes.details_share = within(panes.details_share, 0, 1, defaults.layout.panes.details_share);
    Columns& columns = state.layout.columns;
    if (columns.name) columns.name = within(*columns.name, kNameMinWidth, kMaxExtent, kNameMinWidth);
    for (std::optional<float>& width : columns.widths) {
        if (width) width = within(*width, kColumnMinWidth, kMaxExtent, kColumnMinWidth);
    }
    return state;
}

}  // namespace

WindowStateFile loadWindowState(const std::filesystem::path& file, const std::function<void(std::string)>& log) {
    const std::expected<std::string, FileError> text = readFile(file);
    if (!text) {
        if (!text.error().not_found) {
            log(std::format("cannot read {}, so the defaults are used: {}", kWindowStateFile, text.error().message));
        }
        return {};
    }
    window_state_wire::File read;
    if (const glz::error_ctx error = glz::read<kRead>(read, std::string_view(*text))) {
        log(std::format("cannot parse {}, so the defaults are used: {}", kWindowStateFile,
                        glz::format_error(error.ec)));
        return {};
    }
    return clamped({.width = read.width,
                    .height = read.height,
                    .maximised = read.maximised,
                    .layout = {.panes = {.tree_width = read.tree_width,
                                         .lower_height = read.lower_height,
                                         .details_share = read.details_share,
                                         .details = read.details,
                                         .log = read.log},
                               .columns = {.name = read.name_column, .widths = read.columns}}});
}

std::expected<void, Error> saveWindowState(const std::filesystem::path& file, const WindowStateFile& state) {
    // A splitter keeps what it was dragged to, also where that is more than there is room for.
    const WindowStateFile kept = clamped(state);
    const Panes& panes = kept.layout.panes;
    const window_state_wire::File written{.width = kept.width,
                                          .height = kept.height,
                                          .maximised = kept.maximised,
                                          .tree_width = panes.tree_width,
                                          .lower_height = panes.lower_height,
                                          .details_share = panes.details_share,
                                          .details = panes.details,
                                          .log = panes.log,
                                          .name_column = kept.layout.columns.name,
                                          .columns = kept.layout.columns.widths};
    return writeAtomic(file, glz::write<json::kPretty>(written).value());
}

}  // namespace dwso
