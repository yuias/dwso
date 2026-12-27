#include "ui/view/details.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/lowercase.h"
#include "model/header_rules.h"
#include "model/http_advice.h"
#include "model/task.h"
#include "model/text.h"
#include "ui/look_icons.h"
#include "ui/parts.h"

namespace dwso {
namespace {

// The bar of the Progress row, and the narrowest it gets where the text beside it takes the room.
constexpr float kBarWidth = 160;
constexpr float kBarMinWidth = 32;

struct Error {
    std::string text{};  // the title, if there is one, and what follows it
    size_t title = 0;    // bytes of the title at the start of the text
};

// The advice belongs to the last status, and only a status of an error has one: a download that lost its connection
// after a 200 is explained by its message alone.
std::optional<Error> errorOf(const DownloadTask& task) {
    if (!task.error_message) return std::nullopt;
    const long status = task.last_status_code.value_or(0);
    if (status < 400 || status >= 600) return Error{.text = *task.error_message};
    const HttpAdvice advice = httpAdvice(status);
    const std::string title = "HTTP " + std::to_string(status) + " - " + advice.title;
    return Error{.text = title + "  " + advice.advice, .title = title.size()};
}

struct Headers {
    std::string referrer{};            // empty: that of the policy
    std::vector<std::string> lines{};  // the other headers, by name without regard to case
};

// Every text of a header comes from here, so that a secret value is in none.
Headers headersOf(const DownloadTask& task) {
    Headers out;
    std::vector<std::pair<std::string, std::string>> sorted;
    for (const auto& [name, value] : task.headers) {
        std::string lower = toLowercase(name);
        const std::string_view shown = shownHeaderValue(name, value);
        if (lower == "referer") {
            out.referrer = shown;
        } else {
            sorted.emplace_back(std::move(lower), name + ": " + std::string(shown));
        }
    }
    std::ranges::stable_sort(sorted, {}, &std::pair<std::string, std::string>::first);
    for (auto& [name, line] : sorted) out.lines.push_back(std::move(line));
    return out;
}

std::string_view statusTextId(const DownloadTask& task) {
    // It has no slot yet.
    if (task.status == DownloadStatus::Downloading && !task.started_at) return "gui-status-waiting";
    switch (task.status) {
        case DownloadStatus::Pending: return "gui-status-pending";
        case DownloadStatus::Downloading: return "gui-status-downloading";
        case DownloadStatus::Paused: return "gui-status-paused";
        case DownloadStatus::Completed: return "gui-status-completed";
        case DownloadStatus::Error: return "gui-status-error";
        case DownloadStatus::Deleted: return "gui-status-deleted";
    }
    return "gui-status-pending";
}

// The facts in the grid of the mock: two label columns as wide as their labels, and two value columns that share the
// rest. The error and the rows below the first span the value columns and the second label.
void drawFacts(Frame& frame, const Rect& body, const FocusedTask& shown, ScrollState& scroll) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    const TextStyle& style = frame.look.body;
    const DownloadTask& task = shown.task;
    const float row = sizes.row_height;
    const float gap = sizes.detail_column_gap;

    const std::optional<Error> error = errorOf(task);
    const Headers headers = headersOf(task);
    const float error_start = sizes.pane_padding + sizes.icon_size + sizes.space_3;
    // The space above and below the text of the error box, so that one line of it fills a row.
    const float error_padding = std::max(0.0F, (row - frame.text.get("0", style).height()) / 2);
    TextStyle error_style = style;
    if (error) error_style.strong_prefix = error->title;
    const auto errorLayout = [&](float width) -> const TextLayout& {
        const float column = width - 3 * sizes.pane_padding - sizes.icon_size - sizes.space_3;
        return frame.text.get(error->text, error_style,
                              {.kind = TextLimit::Kind::Wrap, .width = std::max(0.0F, column)});
    };
    const auto heightFor = [&](float width) {
        float height = 2 * sizes.detail_padding_y + row * static_cast<float>(5 + headers.lines.size());
        if (error) height += errorLayout(width).height() + 2 * error_padding + 2 * sizes.space_1;
        return height;
    };
    // A bar lies over the content, so where there is one, the rows make room for it.
    float width = body.width;
    float height = heightFor(width);
    if (height > body.height) {
        width -= sizes.scrollbar_width;
        height = heightFor(width);
    }
    const ScrollArea scrolling{.id = {.kind = "details"},
                               .view = body,
                               .content_width = body.width,
                               .content_height = height,
                               .state = &scroll,
                               .row = row};
    frame.addScroll(scrolling);

    const std::string labels[] = {t.text("gui-detail-status"),         t.text("gui-column-progress"),
                                  t.text("dialog-add-download-url"),   t.text("dialog-item-edit-save-path"),
                                  t.text("dialog-item-edit-referrer"), t.text("settings-folder-headers")};
    const std::string size_label = t.text("gui-column-size");
    float first = 0;
    for (const std::string& label : labels) first = std::max(first, frame.text.get(label, style).width());
    const float second = frame.text.get(size_label, style).width();
    const float left = body.x + sizes.pane_padding;
    const float inner = std::max(0.0F, width - 2 * sizes.pane_padding);
    const float value = left + first + gap;
    const float share = std::max(0.0F, (inner - first - second - 3 * gap) / 2);
    const float label_2 = value + share + gap;
    const float wide = std::max(0.0F, left + inner - value);

    float y = body.y + sizes.detail_padding_y - scroll.y;
    int cells = 0;
    const auto put = [&](const std::string& text, const Color& color, float x, float cell_width) {
        parts::tippedText(frame, {.kind = "detail", .key = std::to_string(cells++)}, text, style, color,
                          {.x = x, .y = y, .width = std::max(0.0F, cell_width), .height = row});
    };
    frame.pushClip(body);

    const bool waiting = task.status == DownloadStatus::Downloading && !task.started_at;
    const DownloadStatus status = waiting ? DownloadStatus::Pending : task.status;
    const Color status_color = parts::statusColor(frame.look, status);
    put(labels[0], p.muted, left, first);
    parts::icon(frame, parts::statusIcon(status), {.x = value + sizes.icon_size / 2, .y = y + row / 2}, status_color);
    put(t.text(statusTextId(task)), status_color, value + sizes.icon_size + sizes.space_3,
        share - sizes.icon_size - sizes.space_3);
    put(size_label, p.muted, label_2, second);
    put(task.size ? formatSize(*task.size) : "\u2013", p.text, label_2 + second + gap, share);
    y += row;

    if (error) {
        y += sizes.space_1;
        const TextLayout& layout = errorLayout(width);
        const Rect box{.x = left, .y = y, .width = inner, .height = layout.height() + 2 * error_padding};
        frame.canvas.fillRect(box, p.error_soft, sizes.radius_md);
        parts::icon(frame, IconName::Error,
                    {.x = box.x + sizes.pane_padding + sizes.icon_size / 2, .y = box.y + row / 2}, p.status_error);
        // Behind a title of its own, the rest is secondary.
        frame.canvas.drawText(layout, {.x = box.x + error_start, .y = box.y + error_padding},
                              error->title > 0 ? p.muted : p.text,
                              error->title > 0 ? std::optional<Color>(p.text) : std::nullopt);
        y += box.height + sizes.space_1;
    }

    // The bar, then the share and what is downloaded. The bar gives way to the text.
    put(labels[1], p.muted, left, first);
    const bool known = task.size && *task.size > 0;
    const uint64_t done = known ? std::min(task.downloaded, *task.size) : 0;
    std::string progress = formatSize(task.downloaded);
    if (known) progress = std::to_string(percent(done, *task.size)) + "% (" + progress + ')';
    const float text_width = frame.text.get(progress, style).width();
    const float bar_width =
            std::min(std::max(std::min(kBarWidth, wide - text_width - sizes.space_3), kBarMinWidth), wide);
    std::optional<float> filled;
    if (known) filled = static_cast<float>(static_cast<double>(done) / static_cast<double>(*task.size));
    parts::progressBar(frame,
                       {.x = value,
                        .y = y + (row - sizes.progress_height) / 2,
                        .width = bar_width,
                        .height = sizes.progress_height},
                       filled, false);
    put(progress, p.text, value + bar_width + sizes.space_3, wide - bar_width - sizes.space_3);
    y += row;

    put(labels[2], p.muted, left, first);
    put(task.url, p.text, value, wide);
    y += row;
    put(labels[3], p.muted, left, first);
    put(shown.directory, p.text, value, wide);
    y += row;
    put(labels[4], p.muted, left, first);
    if (headers.referrer.empty()) {
        put(t.text("details-referrer-policy"), p.muted, value, wide);
    } else {
        put(headers.referrer, p.text, value, wide);
    }
    y += row;
    if (!headers.lines.empty()) put(labels[5], p.muted, left, first);
    for (const std::string& line : headers.lines) {
        put(line, p.muted, value, wide);
        y += row;
    }

    frame.popClip();
    parts::scrollBars(frame, scrolling);
}

}  // namespace

void drawDetails(Frame& frame, const Rect& area, ViewState& state) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    frame.canvas.fillRect(area, frame.look.palette.surface);
    parts::closablePaneTitle(frame, {.x = area.x, .y = area.y, .width = area.width, .height = sizes.header_height},
                             t.text("gui-details"), {.kind = "close", .key = "details"}, t.text("gui-hide-details"));
    if (const FocusedTask* shown = shownTask(frame.snapshot, state)) {
        drawFacts(frame,
                  {.x = area.x,
                   .y = area.y + sizes.header_height,
                   .width = area.width,
                   .height = std::max(0.0F, area.height - sizes.header_height)},
                  *shown, state.details_scroll);
    }
}

void onDetails(const ElementId& id, ViewState& state) {
    if (id == ElementId{.kind = "close", .key = "details"}) state.panes.details = false;
}

}  // namespace dwso
