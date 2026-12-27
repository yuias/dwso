#include "tui/view/status.h"

#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contract/notice.h"
#include "contract/notice_text.h"
#include "front/task_facts.h"
#include "model/text.h"
#include "tui/look.h"

namespace dwso {
namespace {

// The figures give way while the notice has fewer columns.
constexpr int kLeastNotice = 20;
constexpr int kGap = 2;

struct Figure {
    std::string text{};
    std::optional<Target> what{};  // of a click
};

}  // namespace

ftxui::Element statusView(const Snapshot& snapshot, const QueueView& view, std::string_view help_key, const Area& area,
                          std::vector<Hit>& hits) {
    const Translator& t = *snapshot.translator;
    const Running now = running(snapshot);
    std::vector<Figure> figures;
    if (snapshot.undo_batches > 0) {
        figures.push_back(
                {.text = t.text("gui-cmd-undo") + " " + std::to_string(snapshot.undo_batches), .what = hit::Undo{}});
    }
    figures.push_back({.text = t.text("gui-status-downloading") + " " + std::to_string(now.count)});
    figures.push_back({.text = t.text("gui-limit") + " " + std::to_string(snapshot.limit)});
    figures.push_back({.text = t.text("gui-column-speed") + " " + formatSpeed(now.speed)});
    std::string help = t.text("tui-help");
    if (!help_key.empty()) help = std::string(help_key) + " " + help;
    figures.push_back({.text = std::move(help), .what = hit::Help{}});

    // The columns of the figures, with the blank at the end of the line.
    const auto widthFrom = [&figures](size_t first) {
        int width = 1;
        for (size_t i = first; i < figures.size(); ++i) {
            width += ftxui::string_width(figures[i].text) + (i > first ? kGap : 0);
        }
        return width;
    };
    // The notice has a blank on each side.
    const int for_notice = view.notice ? kLeastNotice + 2 : 0;
    size_t first = 0;
    while (first < figures.size() && widthFrom(first) + for_notice > area.width) ++first;
    const int taken = first < figures.size() ? widthFrom(first) : 0;

    ftxui::Elements parts;
    const int room = area.width - taken;
    if (view.notice && room > 1) {
        ftxui::Element notice = cell(" " + noticeText(t, *view.notice), room);
        parts.push_back(isError(*view.notice) ? look::error(std::move(notice)) : std::move(notice));
    } else {
        parts.push_back(cell("", room));
    }
    int x = area.x + room;
    for (size_t i = first; i < figures.size(); ++i) {
        if (i > first) {
            parts.push_back(cell("", kGap));
            x += kGap;
        }
        const int width = ftxui::string_width(figures[i].text);
        parts.push_back(cell(figures[i].text, width));
        if (figures[i].what) {
            hits.push_back(
                    {.box = boxOf({.x = x, .y = area.y, .width = width, .height = 1}), .what = *figures[i].what});
        }
        x += width;
    }
    if (taken > 0) parts.push_back(cell("", 1));
    return ftxui::hbox(std::move(parts));
}

}  // namespace dwso
