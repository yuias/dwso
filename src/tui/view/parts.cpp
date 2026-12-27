#include "tui/view/parts.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/cell.hpp>
#include <ftxui/screen/string.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "tui/fit.h"
#include "tui/look.h"

namespace dwso {

void Scroll::settle(int rows, int total, int cursor) {
    if ((reveal || rows != seen) && cursor >= 0) top = scrolledTo(top, cursor, rows);
    top = std::clamp(top, 0, std::max(0, total - rows));
    seen = rows;
    reveal = false;
    cursor_seen = cursor >= top && cursor < top + rows;
}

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

Area middleOf(const Area& room, int width, int height) {
    Area area{.width = std::clamp(width, 0, room.width), .height = std::clamp(height, 0, room.height)};
    area.x = room.x + (room.width - area.width) / 2;
    area.y = room.y + (room.height - area.height) / 2;
    return area;
}

void drawCard(ftxui::Screen& screen, const Area& area, std::string_view title, std::span<const ftxui::Element> lines,
              int top, std::span<const ftxui::Element> foot) {
    if (area.width <= kCardFrame || area.height < 3) return;
    const int inner = area.width - kCardFrame;
    const int inside = area.height - 2;
    const int under = std::min(static_cast<int>(foot.size()), inside);
    const int seen = inside - under;
    const int total = static_cast<int>(lines.size());

    const auto rule = [](int columns) {
        std::string line;
        for (int i = 0; i < columns; ++i) line += "─";
        return line;
    };
    ftxui::Elements all;
    all.reserve(static_cast<size_t>(area.height));
    // The title has a blank on each side of it and at least one stroke of the edge around that.
    const std::string shown = title.empty() ? std::string() : fitText(oneLine(title), area.width - 6);
    if (shown.empty()) {
        all.push_back(ftxui::text("┌" + rule(area.width - 2) + "┐"));
    } else {
        const int rest = area.width - 5 - ftxui::string_width(shown);
        all.push_back(ftxui::hbox(
                {ftxui::text("┌─ "), ftxui::bold(ftxui::text(shown)), ftxui::text(" " + rule(rest) + "┐")}));
    }
    const auto framed = [&all, inner](ftxui::Element content, ftxui::Element mark) {
        all.push_back(ftxui::hbox({ftxui::text("│ "), content ? std::move(content) : cell("", inner), std::move(mark),
                                   ftxui::text("│")}));
    };
    for (int line = 0; line < seen; ++line) {
        const int at = top + line;
        framed(at >= 0 && at < total ? lines[static_cast<size_t>(at)] : ftxui::Element(),
               thumb(line, top, seen, total));
    }
    for (int line = 0; line < under; ++line) framed(foot[static_cast<size_t>(line)], ftxui::text(" "));
    all.push_back(ftxui::text("└" + rule(area.width - 2) + "┘"));

    // The terminal gives a character of two columns both of them, so one that reaches into the card from the left, or
    // out of it on the right, would move the rest of its line. It goes as a whole.
    const int right = area.x + area.width - 1;
    for (int y = area.y; y < area.y + area.height; ++y) {
        if (area.x > 0 && ftxui::string_width(screen.CellAt(area.x - 1, y).character) == 2) {
            screen.CellAt(area.x - 1, y).character = " ";
        }
        if (right + 1 < screen.dimx() && ftxui::string_width(screen.CellAt(right, y).character) == 2) {
            screen.CellAt(right + 1, y).character = " ";
        }
        for (int x = area.x; x <= right; ++x) {
            screen.CellAt(x, y) = ftxui::Cell();
            screen.CellAt(x, y).character = " ";
        }
    }
    const ftxui::Element card = ftxui::vbox(std::move(all));
    card->ComputeRequirement();
    card->SetBox(boxOf(area));
    card->Render(screen);
}

void addCardHits(std::vector<Hit>& hits, const ftxui::Screen& screen, const Area& card) {
    hits.push_back({.box = boxOf({.width = screen.dimx(), .height = screen.dimy()}), .what = hit::Beside{}});
    if (card.width > 0 && card.height > 0) hits.push_back({.box = boxOf(card), .what = hit::OfCard{}});
}

}  // namespace dwso
