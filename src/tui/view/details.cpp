#include "tui/view/details.h"

#include <algorithm>
#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/time.h"
#include "front/task_facts.h"
#include "model/task.h"
#include "model/text.h"
#include "tui/fit.h"
#include "tui/look.h"

namespace dwso {
namespace {

// One line of the facts.
struct Fact {
    std::string label{};
    std::string value{};
    ftxui::Decorator style = ftxui::nothing;  // of the value
    bool wide = false;                        // it has no label and all of the width
};

struct Facts {
    int label_width = 0;
    std::vector<Fact> lines{};
};

// The facts that the details of the window have, in the same order, wrapped to `width` columns.
Facts factsOf(const Translator& t, const FocusedTask& shown, int width) {
    const DownloadTask& task = shown.task;
    const std::string status = t.text("gui-detail-status");
    const std::string size = t.text("gui-column-size");
    const std::string progress = t.text("gui-column-progress");
    const std::string url = t.text("dialog-add-download-url");
    const std::string path = t.text("dialog-item-edit-save-path");
    const std::string referrer = t.text("dialog-item-edit-referrer");
    const std::string headers = t.text("settings-folder-headers");
    Facts facts;
    for (const std::string* label : {&status, &size, &progress, &url, &path, &referrer, &headers}) {
        facts.label_width = std::max(facts.label_width, ftxui::string_width(*label) + 1);
    }
    // Without room beside them the labels are left out.
    if (width - facts.label_width < 2) facts.label_width = 0;
    const auto add = [&](std::string label, std::string_view value, const ftxui::Decorator& style = ftxui::nothing) {
        for (std::string& line : wrapText(oneLine(value), width - facts.label_width)) {
            facts.lines.push_back({.label = std::exchange(label, {}), .value = std::move(line), .style = style});
        }
    };

    const bool waiting = task.status == DownloadStatus::Downloading && !task.started_at;
    const DownloadStatus colored = waiting ? DownloadStatus::Pending : task.status;
    add(status, t.text(statusTextId(task)),
        [colored](ftxui::Element element) { return look::status(std::move(element), colored); });
    add(size, task.size ? formatSize(*task.size) : "-");
    if (const std::optional<TaskError> error = errorOf(task)) {
        for (std::string& line : wrapText(oneLine(error->text), width)) {
            facts.lines.push_back({.value = std::move(line), .style = look::error, .wide = true});
        }
    }
    std::string done = formatSize(task.downloaded);
    if (task.size && *task.size > 0) {
        done = std::to_string(percent(std::min(task.downloaded, *task.size), *task.size)) + "% (" + done + ')';
    }
    add(progress, done);
    add(url, task.url);
    add(path, shown.directory);
    const ShownHeaders shown_headers = headersOf(task);
    if (shown_headers.referrer.empty()) {
        add(referrer, t.text("details-referrer-policy"), look::muted);
    } else {
        add(referrer, shown_headers.referrer);
    }
    bool first = true;
    for (const auto& [name, value] : shown_headers.others) {
        add(first ? headers : std::string(), name + ": " + value);
        first = false;
    }
    if (!task.logs.empty()) facts.lines.emplace_back();
    return facts;
}

std::vector<std::string> linesOfEntry(const LogEntry& entry, int width) {
    std::string_view level = "INFO ";
    if (entry.level == LogLevel::Warn) level = "WARN ";
    if (entry.level == LogLevel::Error) level = "ERROR";
    // The time of day of `YYYY-MM-DD hh:mm:ss`.
    return wrapText(
            localTimeText(entry.timestamp).substr(11, 8) + " " + std::string(level) + " " + oneLine(entry.message),
            width);
}

}  // namespace

ftxui::Element detailsView(const Translator& translator, const FocusedTask* shown, DetailsScroll& scroll, bool keys,
                           const Area& area, size_t& laid_out) {
    const std::string title = translator.text("gui-details");
    // A blank at the left, and the column of the thumb at the right.
    const int width = area.width - 2;
    const int seen = area.height - 1;
    if (shown == nullptr || width <= 0 || seen <= 0) {
        // The moves were meant for a text that is not there.
        scroll.to_end = false;
        scroll.move = 0;
        return paneOf(title, keys, {}, area);
    }
    const DownloadTask& task = shown->task;
    if (scroll.task != task.id) scroll = {.task = task.id};

    const Facts facts = factsOf(translator, *shown, width);
    const size_t entries = task.logs.size();
    // Block 0 is the facts and block n is the n-th newest entry of the log.
    const auto entryOf = [entries](size_t block) { return entries - block; };
    const auto linesOf = [&](size_t block) {
        if (block == 0) return static_cast<int>(facts.lines.size());
        ++laid_out;
        return static_cast<int>(linesOfEntry(task.logs[entryOf(block)], width).size());
    };

    // The last place that can be the first line seen: `seen` lines from the end.
    size_t last_block = entries;
    int last_line = 0;
    for (int missing = seen;; --last_block) {
        const int lines = linesOf(last_block);
        if (lines >= missing || last_block == 0) {
            last_line = std::max(0, lines - missing);
            break;
        }
        missing -= lines;
    }

    size_t block = 0;
    if (scroll.entry && entries > 0) block = entryOf(std::min(*scroll.entry, entries - 1));
    int line = scroll.line;
    if (scroll.to_end) {
        block = last_block;
        line = last_line;
    } else {
        line = std::clamp(line, 0, std::max(0, linesOf(block) - 1));
    }
    for (int move = scroll.move; move > 0 && (block < last_block || line < last_line); --move) {
        if (line + 1 < linesOf(block)) {
            ++line;
        } else {
            ++block;
            line = 0;
        }
    }
    for (int move = scroll.move; move < 0 && (block > 0 || line > 0); ++move) {
        if (line > 0) {
            --line;
        } else {
            --block;
            line = std::max(0, linesOf(block) - 1);
        }
    }
    if (block > last_block || (block == last_block && line > last_line)) {
        block = last_block;
        line = last_line;
    }
    scroll.entry.reset();
    if (block > 0) scroll.entry = entryOf(block);
    scroll.line = line;
    scroll.to_end = false;
    scroll.move = 0;

    // The thumb counts an entry of the log as one line, so that the others need not be wrapped.
    const int total = static_cast<int>(facts.lines.size() + entries);
    const bool at_end = block == last_block && line == last_line;
    const bool all = last_block == 0 && last_line == 0;
    const int before = block == 0 ? line : static_cast<int>(facts.lines.size() + block) - 1;
    const int shown_total = all ? seen : std::max(total, seen + 1);
    const int top = at_end ? shown_total - seen : std::min(before, shown_total - seen - 1);

    ftxui::Elements lines;
    const auto add = [&](ftxui::Element content) {
        const int at = static_cast<int>(lines.size());
        lines.push_back(ftxui::hbox({cell("", 1), std::move(content), thumb(at, std::max(0, top), seen, shown_total)}));
    };
    const auto full = [&] { return static_cast<int>(lines.size()) >= seen; };
    for (size_t at = block; at <= entries && !full(); ++at) {
        const size_t from = at == block ? static_cast<size_t>(line) : 0;
        if (at == 0) {
            for (size_t i = from; i < facts.lines.size() && !full(); ++i) {
                const Fact& fact = facts.lines[i];
                const int label_width = fact.wide ? 0 : facts.label_width;
                add(ftxui::hbox({look::muted(cell(fact.label, label_width)),
                                 fact.style(cell(fact.value, width - label_width))}));
            }
        } else {
            const LogEntry& entry = task.logs[entryOf(at)];
            ++laid_out;
            const std::vector<std::string> wrapped = linesOfEntry(entry, width);
            for (size_t i = from; i < wrapped.size() && !full(); ++i) {
                ftxui::Element content = cell(wrapped[i], width);
                add(entry.level == LogLevel::Error ? look::error(std::move(content)) : std::move(content));
            }
        }
    }
    return paneOf(title, keys, std::move(lines), area);
}

}  // namespace dwso
