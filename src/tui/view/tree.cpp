#include "tui/view/tree.h"

#include <algorithm>
#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <string>
#include <utility>
#include <vector>

#include "tui/look.h"

namespace dwso {

ftxui::Element treeView(const Snapshot& snapshot, const QueueView& view, bool keys, int top, const Area& area,
                        std::vector<Hit>& hits) {
    const int total = static_cast<int>(snapshot.folders.size()) + 1;
    const int seen = std::max(0, area.height - 1);
    // Without the column of the thumb.
    const int inner = std::max(0, area.width - 1);
    ftxui::Elements lines;
    for (int line = 0; line < seen && top + line < total; ++line) {
        const auto index = static_cast<size_t>(top + line);
        const bool history = index == snapshot.folders.size();
        const std::string name = history ? snapshot.translator->text("gui-history") : snapshot.folders[index].name;
        const std::string count =
                std::to_string(history ? snapshot.history.size() : snapshot.folders[index].rows.size());
        const std::string text = " " + padded(name, inner - 2 - static_cast<int>(count.size())) + " " + count;
        ftxui::Element row = cell(text, inner);
        const bool current = history ? view.history : !view.history && snapshot.folders[index].id == view.folder;
        if (current) row = look::cursor(std::move(row), keys);
        lines.push_back(ftxui::hbox({std::move(row), thumb(line, top, seen, total)}));
        if (area.width > 0) {
            Target what = hit::OfHistory{};
            if (!history) what = hit::OfFolder{.id = snapshot.folders[index].id};
            hits.push_back({.box = boxOf({.x = area.x, .y = area.y + 1 + line, .width = area.width, .height = 1}),
                            .what = std::move(what)});
        }
    }
    return paneOf(snapshot.translator->text("gui-folders"), keys, std::move(lines), area);
}

}  // namespace dwso
