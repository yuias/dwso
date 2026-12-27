#include "ui/view/bars.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contract/notice_text.h"
#include "front/command.h"
#include "model/text.h"
#include "ui/look_icons.h"
#include "ui/parts.h"

namespace dwso {
namespace {

// The narrowest search field. Where the line has less room than the usual width, the counts go under it.
constexpr float kSearchMinWidth = 96;

struct Figure {
    std::string label;
    std::string value;
};

void topLine(Frame& frame, const Rect& area) {
    frame.canvas.fillRect({.x = area.x, .y = area.y, .width = area.width, .height = frame.look.sizes.hairline},
                          frame.look.palette.line);
}

float widthOf(Frame& frame, const std::string& shown) { return frame.text.get(shown, frame.look.body).width(); }

// The notice of the last action, or while a drag is over the window where it would drop. It ends at `end`.
void drawNotice(Frame& frame, const Rect& area, float end, const ViewState& state) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    float start = area.x + sizes.pane_padding;
    const float centre = area.y + area.height / 2;
    const auto line = [&](ElementId id, const std::string& message, const Color& color) {
        parts::tippedText(frame, std::move(id), message, frame.look.body, color,
                          {.x = start, .y = area.y, .width = end - sizes.pane_padding - start, .height = area.height});
    };

    if (state.drop) {
        const auto folder = std::ranges::find(frame.snapshot.folders, state.drop->folder, &FolderEntry::id);
        if (folder != frame.snapshot.folders.end()) {
            if (end <= start + sizes.icon_size + sizes.space_3) return;
            parts::icon(frame, IconName::Add, {.x = start + sizes.icon_size / 2, .y = centre}, p.accent_text);
            start += sizes.icon_size + sizes.space_3;
            line({.kind = "drop-notice"}, t.text("gui-drop-target", {{"folder", folder->name}}), p.accent_text);
            return;
        }
    }
    if (!state.notice || end <= area.x) return;
    const std::string message = noticeText(t, *state.notice);
    if (message.empty()) return;
    const bool error = isError(*state.notice);
    if (error) {
        // The fill reaches to the edge of the window.
        frame.canvas.fillRect({.x = area.x, .y = area.y, .width = end - area.x, .height = area.height}, p.error_soft);
        parts::icon(frame, IconName::Error, {.x = start + sizes.icon_size / 2, .y = centre}, p.error);
        start += sizes.icon_size + sizes.space_3;
    }
    line({.kind = "notice"}, message, error ? p.error : p.text);
}

}  // namespace

void drawSummary(Frame& frame, const Rect& area, ViewState& state) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    frame.canvas.fillRect(area, p.chrome);
    frame.canvas.fillRect(
            {.x = area.x, .y = area.y + area.height - sizes.hairline, .width = area.width, .height = sizes.hairline},
            p.line);

    // A download that waits for a slot counts as pending, so the parts add up to the total of a folder.
    const std::vector<const Row*> rows = shownRows(frame.snapshot, state);
    const auto with = [&rows](DownloadStatus status) {
        return static_cast<size_t>(
                std::ranges::count_if(rows, [status](const Row* row) { return row->shownStatus() == status; }));
    };
    std::vector<std::pair<std::string_view, size_t>> counts{{"gui-count-total", rows.size()}};
    if (state.history) {
        counts.emplace_back("gui-status-completed", with(DownloadStatus::Completed));
        counts.emplace_back("gui-status-deleted", with(DownloadStatus::Deleted));
    } else {
        counts.emplace_back("gui-status-downloading", with(DownloadStatus::Downloading));
        counts.emplace_back("gui-status-pending", with(DownloadStatus::Pending));
        counts.emplace_back("gui-status-paused", with(DownloadStatus::Paused));
        counts.emplace_back("gui-count-failed", with(DownloadStatus::Error));
    }

    const float right = area.x + area.width - sizes.pane_padding;
    float x = area.x + sizes.pane_padding;
    for (const auto& [id, count] : counts) {
        x += parts::text(frame, t.text(id), frame.look.body, p.muted,
                         {.x = x, .y = area.y, .width = right - x, .height = area.height})
                     .width +
             sizes.space_2;
        x += parts::text(frame, std::to_string(count), frame.look.body, p.text,
                         {.x = x, .y = area.y, .width = right - x, .height = area.height})
                     .width +
             sizes.space_6;
    }
    if (!state.history) return;

    // At the end of the line, lower than the line so that it keeps a gap to the lines above and below.
    const float width = std::min(std::max(std::min(sizes.field_width, right - x), kSearchMinWidth), right - area.x);
    const float height = area.height - sizes.space_2;
    const Rect field{.x = right - width, .y = area.y + (area.height - height) / 2, .width = width, .height = height};
    // The icon sits in the padding of the field, a little nearer to its edge than a text does.
    const float nearer = sizes.space_1;
    state.search_box.setInset(sizes.icon_size + sizes.space_3 - nearer);
    parts::field(frame, {.kind = "search"}, field, state.search_box, t.text("gui-search-history"));
    parts::icon(frame, IconName::Search,
                {.x = field.x + sizes.hairline + sizes.space_3 - nearer + sizes.icon_size / 2,
                 .y = field.y + field.height / 2},
                p.muted);
}

void drawStatus(Frame& frame, const Rect& area, ViewState& state) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    frame.canvas.fillRect(area, p.chrome);
    topLine(frame, area);

    // What runs; a download that waits for a slot does not.
    size_t running = 0;
    double speed = 0;
    for (const FolderEntry& folder : frame.snapshot.folders) {
        for (const Row& row : folder.rows) {
            if (row.shownStatus() != DownloadStatus::Downloading) continue;
            ++running;
            speed += row.speed.value_or(0);
        }
    }
    std::vector<Figure> figures{{t.text("gui-status-downloading"), std::to_string(running)},
                                {t.text("gui-limit"), std::to_string(frame.snapshot.limit)},
                                {t.text("gui-column-speed"), formatSpeed(speed)}};
    const bool undo = frame.snapshot.undo_batches > 0;
    if (undo) figures.insert(figures.begin(), {t.text("gui-cmd-undo"), std::to_string(frame.snapshot.undo_batches)});

    // The figures are laid out from the right end at their own width, so it is the notice that is cut.
    const float gap = sizes.status_gap;
    std::vector<float> widths;
    float total = 0;
    for (size_t i = 0; i < figures.size(); ++i) {
        float width = widthOf(frame, figures[i].label) + sizes.space_2 + widthOf(frame, figures[i].value);
        // Undo is a button and has a padding of its own.
        if (undo && i == 0) width += 2 * sizes.space_3;
        widths.push_back(width);
        total += width + (i > 0 ? sizes.hairline + 2 * gap : 0);
    }
    float x = std::max(area.x, area.x + area.width - sizes.pane_padding - total);
    const float figures_left = x;

    for (size_t i = 0; i < figures.size(); ++i) {
        Rect inner{.x = x, .y = area.y, .width = widths[i], .height = area.height};
        if (undo && i == 0) {
            const ElementId id{.kind = "undo"};
            const Rect button{
                    .x = x, .y = area.y + sizes.space_2 / 2, .width = widths[i], .height = area.height - sizes.space_2};
            if (frame.pressed(id)) {
                frame.canvas.fillRect(button, p.press, sizes.radius_md);
                frame.canvas.strokeRect(button, p.muted, sizes.hairline, sizes.radius_md);
            } else if (frame.hovered(id)) {
                frame.canvas.fillRect(button, p.hover, sizes.radius_md);
            }
            frame.add({.id = id, .rect = button, .role = Role::Button, .name = figures[i].label});
            inner.x += sizes.space_3;
            inner.width -= 2 * sizes.space_3;
        }
        const float label = parts::text(frame, figures[i].label, frame.look.body, p.muted, inner).width;
        parts::text(frame, figures[i].value, frame.look.body, p.text,
                    {.x = inner.x + label + sizes.space_2,
                     .y = inner.y,
                     .width = inner.width - label - sizes.space_2,
                     .height = inner.height});
        x += widths[i];
        if (i + 1 < figures.size()) {
            x += gap;
            frame.canvas.fillRect({.x = x,
                                   .y = area.y + (area.height - sizes.icon_size) / 2,
                                   .width = sizes.hairline,
                                   .height = sizes.icon_size},
                                  p.border);
            x += sizes.hairline + gap;
        }
    }

    drawNotice(frame, area, figures_left - gap, state);
}

void onStatus(const ElementId& id, ViewState& state, const Snapshot& snapshot, WindowHost& host) {
    if (id.kind == "undo") run(Command::Undo, state, snapshot, host);
}

}  // namespace dwso
