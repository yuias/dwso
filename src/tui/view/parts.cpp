#include "tui/view/parts.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "tui/fit.h"
#include "tui/look.h"

namespace dwso {

ftxui::Box boxOf(const Area& area) {
    return {.x_min = area.x, .x_max = area.x + area.width - 1, .y_min = area.y, .y_max = area.y + area.height - 1};
}

std::string oneLine(std::string_view text) {
    std::string out(text);
    std::ranges::replace_if(out, [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
    return out;
}

std::string padded(std::string_view text, int columns) {
    std::string out = fitText(oneLine(text), columns);
    const int rest = columns - ftxui::string_width(out);
    if (rest > 0) out.append(static_cast<size_t>(rest), ' ');
    return out;
}

std::string rightAligned(std::string_view text, int columns) {
    const std::string cut = fitText(oneLine(text), columns);
    const int rest = std::max(0, columns - ftxui::string_width(cut));
    return std::string(static_cast<size_t>(rest), ' ') + cut;
}

ftxui::Element cell(std::string_view text, int columns) {
    if (columns <= 0) return ftxui::emptyElement();
    return ftxui::text(padded(text, columns));
}

int scrolledTo(int top, int cursor, int seen) {
    return std::min(std::max(top, cursor - std::max(1, seen) + 1), cursor);
}

ftxui::Element thumb(int line, int top, int seen, int total) {
    if (total <= seen || seen <= 0) return ftxui::text(" ");
    const int size = std::max(1, static_cast<int>(int64_t{seen} * seen / total));
    // The end of the track is the end of the text.
    const int at = top >= total - seen ? seen - size
                                       : static_cast<int>(int64_t{std::max(0, top)} * (seen - size) / (total - seen));
    return ftxui::text(line >= at && line < at + size ? "┃" : " ");
}

ftxui::Element paneOf(std::string_view title, bool keys, ftxui::Elements lines, const Area& area) {
    if (area.width <= 0 || area.height <= 0) return ftxui::emptyElement();
    ftxui::Elements all;
    all.reserve(static_cast<size_t>(area.height));
    all.push_back(look::title(cell(" " + std::string(title), area.width), keys));
    for (ftxui::Element& line : lines) {
        if (all.size() == static_cast<size_t>(area.height)) break;
        all.push_back(std::move(line));
    }
    while (all.size() < static_cast<size_t>(area.height)) all.push_back(cell("", area.width));
    return ftxui::vbox(std::move(all));
}

}  // namespace dwso
