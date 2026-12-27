#include "tui/view/list.h"

#include <algorithm>
#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "front/task_facts.h"
#include "model/text.h"
#include "tui/fit.h"
#include "tui/look.h"

namespace dwso {
namespace {

// The widths of the longest values: `1023.99 MB`, `100%`, `1023.9 MB/s` and `99:59:59`.
constexpr int kSizeWidth = 10;
constexpr int kPercentWidth = 5;
constexpr int kSpeedWidth = 11;
constexpr int kRemainingWidth = 9;
// Columns are left out while the name would have fewer.
constexpr int kLeastName = 20;
// A blank, the mark and a blank.
constexpr int kMarkWidth = 3;

// The width of each column; 0 for one that is left out.
struct Columns {
    int status = 0;
    int name = 0;
    int size = kSizeWidth;
    int percent = kPercentWidth;
    int speed = kSpeedWidth;
    int remaining = kRemainingWidth;
};

Columns columnsFor(int width, int status_width) {
    Columns columns{.status = status_width};
    // Each column but the name has a blank before the next.
    const auto taken = [&columns] {
        int sum = kMarkWidth;
        for (const int column : {columns.status, columns.size, columns.percent, columns.speed, columns.remaining}) {
            if (column > 0) sum += column + 1;
        }
        return sum;
    };
    for (int* column : {&columns.remaining, &columns.speed, &columns.size, &columns.percent, &columns.status}) {
        if (width - taken() >= kLeastName) break;
        *column = 0;
    }
    columns.name = std::max(0, width - taken());
    return columns;
}

std::string percentText(const Row& row) {
    if (!row.size || *row.size == 0) return {};
    return std::to_string(percent(std::min(row.downloaded, *row.size), *row.size)) + '%';
}

}  // namespace

ftxui::Element listView(const Snapshot& snapshot, const QueueView& view, std::span<const Row* const> rows, bool keys,
                        int top, const Area& area, std::vector<Hit>& hits, size_t& laid_out, LineEdit* search,
                        std::optional<Caret>& caret) {
    const Translator& t = *snapshot.translator;
    int status_width = 0;
    for (const DownloadStatus status : {DownloadStatus::Pending, DownloadStatus::Downloading, DownloadStatus::Paused,
                                        DownloadStatus::Completed, DownloadStatus::Error, DownloadStatus::Deleted}) {
        status_width = std::max(status_width, ftxui::string_width(t.text(statusTextId(status))));
    }
    const int total = static_cast<int>(rows.size());
    const int seen = std::max(0, area.height - 1);
    // Without the column of the thumb.
    const int inner = std::max(0, area.width - 1);
    const Columns columns = columnsFor(inner, status_width);

    ftxui::Elements lines;
    for (int line = 0; line < seen && top + line < total; ++line) {
        const Row& row = *rows[static_cast<size_t>(top + line)];
        ++laid_out;
        std::string rest = padded(fitName(oneLine(row.name), columns.name), columns.name);
        const auto add = [&rest](const std::string& value, int width) {
            if (width > 0) rest += " " + rightAligned(value, width);
        };
        add(row.size ? formatSize(*row.size) : std::string(), columns.size);
        add(percentText(row), columns.percent);
        add(row.speed ? formatSpeed(*row.speed) : std::string(), columns.speed);
        add(row.remaining ? formatDuration(*row.remaining) : std::string(), columns.remaining);

        ftxui::Elements parts{cell(view.selection.contains(row.id) ? " * " : "   ", std::min(inner, kMarkWidth))};
        if (columns.status > 0) {
            const DownloadStatus status = row.shownStatus();
            parts.push_back(look::status(cell(t.text(statusTextId(status)), columns.status), status));
            parts.push_back(cell("", 1));
        }
        const int before = kMarkWidth + (columns.status > 0 ? columns.status + 1 : 0);
        parts.push_back(cell(rest, inner - before));
        ftxui::Element content = ftxui::hbox(std::move(parts));
        if (view.selection.focus() == row.id) content = look::cursor(std::move(content), keys);
        lines.push_back(ftxui::hbox({std::move(content), thumb(line, top, seen, total)}));
        if (area.width > 0) {
            hits.push_back({.box = boxOf({.x = area.x, .y = area.y + 1 + line, .width = area.width, .height = 1}),
                            .what = hit::OfRow{.id = row.id}});
        }
    }

    std::string title;
    if (view.history) {
        title = t.text("gui-history");
    } else if (const auto folder = std::ranges::find(snapshot.folders, view.folder, &FolderEntry::id);
               folder != snapshot.folders.end()) {
        title = folder->name;
    }
    title += " ";
    if (view.selection.size() > 0) title += std::to_string(view.selection.size()) + '/';
    title += std::to_string(total);
    if (view.history && (search != nullptr || !view.search.empty())) {
        // A fixed mark, then the searched text. paneOf puts a blank before the title.
        title += "  / ";
        const int before = 1 + ftxui::string_width(title);
        if (search == nullptr) {
            title += view.search;
        } else if (const int room = area.width - before; room > 0 && area.height > 0) {
            const LineEdit::View field = search->view(room);
            title += field.text;
            caret = Caret{.x = area.x + before + field.caret, .y = area.y};
        }
        if (area.width > 0) {
            hits.push_back({.box = boxOf({.x = area.x, .y = area.y, .width = area.width, .height = 1}),
                            .what = hit::OfSearch{}});
        }
    }
    return paneOf(title, keys, std::move(lines), area);
}

}  // namespace dwso
