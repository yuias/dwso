#include "tui/picker.h"

#include <algorithm>
#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <string>
#include <utility>
#include <vector>

#include "contract/translator.h"
#include "tui/look.h"

namespace dwso::tui {
namespace {

// Of a card that is higher or wider than it needs to be.
constexpr int kMostWidth = 76;
// The mark of the shown folder and the blank behind it.
constexpr int kMarkWidth = 2;

int indexOf(const Snapshot& snapshot, std::string_view id) {
    const auto found = std::ranges::find(snapshot.folders, id, &FolderEntry::id);
    return found == snapshot.folders.end() ? -1 : static_cast<int>(found - snapshot.folders.begin());
}

}  // namespace

void stepPicker(Picker& picker, const Snapshot& snapshot, Step step) {
    const auto last = static_cast<ptrdiff_t>(snapshot.folders.size()) - 1;
    if (last < 0) return;
    ptrdiff_t to = 0;
    if (step.kind == Step::Kind::Last) to = last;
    if (step.kind == Step::Kind::Rows) {
        const int from = indexOf(snapshot, picker.highlight);
        to = from < 0 ? 0 : std::clamp<ptrdiff_t>(from + step.rows, 0, last);
    }
    picker.highlight = snapshot.folders[static_cast<size_t>(to)].id;
    picker.scroll.reveal = true;
}

void drawPicker(ftxui::Screen& screen, Picker& picker, const Snapshot& snapshot, std::string_view shown,
                const Area& room, std::vector<Hit>& hits) {
    const std::string title = snapshot.translator->text(picker.moved ? "gui-change-folder" : "gui-folders");
    const auto total = static_cast<int>(snapshot.folders.size());
    // The title stands in the edge with a blank on each side.
    int inner = ftxui::string_width(title) + 2;
    for (const FolderEntry& folder : snapshot.folders) {
        inner = std::max(inner, kMarkWidth + ftxui::string_width(folder.name));
    }
    const Area area = middleOf(room, std::min(inner + kCardFrame, kMostWidth), total + 2);
    inner = area.width - kCardFrame;
    const int seen = std::max(0, area.height - 2);
    picker.scroll.settle(seen, total, indexOf(snapshot, picker.highlight));

    ftxui::Elements lines;
    for (const FolderEntry& folder : snapshot.folders) {
        ftxui::Element line = cell((folder.id == shown ? "* " : "  ") + folder.name, inner);
        if (folder.id == picker.highlight) line = look::cursor(std::move(line), true);
        lines.push_back(std::move(line));
    }
    drawCard(screen, area, title, lines, picker.scroll.top);
    addCardHits(hits, screen, area);
    for (int line = 0; line < seen && picker.scroll.top + line < total; ++line) {
        if (inner <= 0) break;
        hits.push_back(
                {.box = boxOf({.x = area.x + 1, .y = area.y + 1 + line, .width = area.width - 2, .height = 1}),
                 .what = hit::OfChoice{.id = snapshot.folders[static_cast<size_t>(picker.scroll.top + line)].id}});
    }
}

}  // namespace dwso::tui
