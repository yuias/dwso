#include "ui/view/list.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "model/text.h"
#include "ui/parts.h"

namespace dwso {
namespace {

// The ids of the header texts, in the order of the columns.
constexpr std::array<std::string_view, kColumnCount> kLabels = {
        "gui-column-name",    "gui-column-size",      "gui-column-downloaded", "gui-column-progress",
        "gui-column-elapsed", "gui-column-remaining", "gui-column-speed",      "gui-column-retries"};
// Numbers end at the right edge of their column; the texts begin at the left.
constexpr std::array<parts::Align, kColumnCount> kAligns = {parts::Align::Start, parts::Align::End, parts::Align::End,
                                                            parts::Align::Start, parts::Align::End, parts::Align::End,
                                                            parts::Align::End,   parts::Align::End};
// A cell without a value.
const std::string kDash = "\u2013";

// The left edge of each column and the right edge of the last.
using Edges = std::array<float, kColumnCount + 1>;

void drawRow(Frame& frame, const Row& row, const Rect& rect, const Edges& edges, bool selected) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const TextStyle& body = frame.look.body;
    // The name has the padding of the pane on both sides, the others that of a cell.
    const auto cell = [&](size_t column) {
        const float padding = column == 0 ? sizes.pane_padding : sizes.cell_padding;
        return Rect{.x = edges[column] + padding,
                    .y = rect.y,
                    .width = edges[column + 1] - edges[column] - 2 * padding,
                    .height = rect.height};
    };
    const float centre = rect.y + rect.height / 2;

    const Rect name = cell(0);
    const DownloadStatus status = row.shownStatus();
    parts::icon(frame, parts::statusIcon(status), {.x = name.x + sizes.icon_size / 2, .y = centre},
                parts::statusColor(frame.look, status));
    const float indent = sizes.icon_size + sizes.cell_gap;
    parts::tippedText(frame, {.kind = "name", .key = row.id.text()}, row.name, body, p.text,
                      {.x = name.x + indent, .y = rect.y, .width = name.width - indent, .height = rect.height});

    // The numbers are muted, and as bright as the name on a selected row.
    const Color number = selected ? p.text : p.muted;
    const std::pair<size_t, std::string> numbers[] = {{1, row.size ? formatSize(*row.size) : kDash},
                                                      {2, formatSize(row.downloaded)},
                                                      {4, row.elapsed ? formatDuration(*row.elapsed) : kDash},
                                                      {5, row.remaining ? formatDuration(*row.remaining) : kDash},
                                                      {6, row.speed ? formatSpeed(*row.speed) : kDash},
                                                      {7, std::to_string(row.retries)}};
    for (const auto& [column, shown] : numbers) {
        parts::text(frame, shown, body, number, cell(column), parts::Align::End);
    }

    // The bar, then the percentage in a box of five digits.
    const Rect area = cell(3);
    const float box = std::max(area.x + area.width - kPercentWidth, area.x);
    const bool known = row.size && *row.size > 0;
    const uint64_t done = known ? std::min(row.downloaded, *row.size) : 0;
    parts::text(frame, known ? std::to_string(percent(done, *row.size)) + '%' : kDash, body, p.text,
                {.x = box, .y = rect.y, .width = area.x + area.width - box, .height = rect.height}, parts::Align::End);
    // The exact share, so that a bar is full only when the file is.
    std::optional<float> share;
    if (known) share = static_cast<float>(static_cast<double>(done) / static_cast<double>(*row.size));
    parts::progressBar(frame,
                       {.x = area.x,
                        .y = centre - sizes.progress_height / 2,
                        .width = std::max(box - sizes.space_3 - area.x, 0.0F),
                        .height = sizes.progress_height},
                       share, selected);
}

// Over the rows that scrolled under it, with the edges that drag the widths.
void drawHeader(Frame& frame, const Rect& header, const Edges& edges) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    frame.canvas.fillRect(header, p.surface);
    for (size_t column = 0; column < kColumnCount; ++column) {
        // The first header starts at the left edge of the pane.
        const float left = column == 0 ? sizes.pane_padding : sizes.cell_padding;
        parts::text(frame, t.text(kLabels[column]), frame.look.body, p.muted,
                    {.x = edges[column] + left,
                     .y = header.y,
                     .width = edges[column + 1] - edges[column] - left - sizes.cell_padding,
                     .height = header.height},
                    kAligns[column]);
    }
    frame.canvas.fillRect({.x = header.x,
                           .y = header.y + header.height - sizes.hairline,
                           .width = header.width,
                           .height = sizes.hairline},
                          p.line);

    // The edge between two headers is a short line; it grows to the full height under the pointer and while it is
    // dragged.
    for (size_t column = 0; column + 1 < kColumnCount; ++column) {
        const float x = edges[column + 1];
        ElementId id{.kind = "column", .key = std::to_string(column)};
        float width = sizes.hairline;
        float inset = sizes.space_2;
        Color color = p.border;
        if (frame.pressed(id) || frame.hovered(id)) {
            width = sizes.focus_ring;
            inset = 0;
            color = frame.pressed(id) ? p.accent : p.scrollbar;
        }
        frame.canvas.fillRect(
                {.x = x - width / 2, .y = header.y + inset, .width = width, .height = header.height - 2 * inset},
                color);
        frame.add({.id = std::move(id),
                   .rect = {.x = x - sizes.splitter_size / 2,
                            .y = header.y,
                            .width = sizes.splitter_size,
                            .height = header.height},
                   .role = Role::Splitter,
                   .name = t.text(kLabels[column]),
                   .cursor = CursorKind::ResizeHorizontal});
    }
}

}  // namespace

std::array<float, kColumnCount> columnWidths(const Columns& columns, float available, const tokens::Sizes& sizes) {
    const std::array<float, kColumnCount - 1> defaults = {sizes.col_size,    sizes.col_downloaded, sizes.col_progress,
                                                          sizes.col_elapsed, sizes.col_remaining,  sizes.col_speed,
                                                          sizes.col_retries};
    std::array<float, kColumnCount> widths{};
    float others = 0;
    for (size_t i = 0; i < defaults.size(); ++i) {
        widths[i + 1] = std::max(columns.widths[i].value_or(defaults[i]), kColumnMinWidth);
        others += widths[i + 1];
    }
    widths[0] = std::max(columns.name.value_or(available - others), kNameMinWidth);
    return widths;
}

void dragColumn(ViewState& state, size_t column, float width) {
    if (column == 0) {
        state.columns.name = std::max(width, kNameMinWidth);
    } else {
        state.columns.widths[column - 1] = std::max(width, kColumnMinWidth);
    }
}

std::vector<Uuid> shownIds(const Snapshot& snapshot, const ViewState& state) {
    const std::vector<const Row*> rows = shownRows(snapshot, state);
    std::vector<Uuid> ids;
    ids.reserve(rows.size());
    for (const Row* row : rows) ids.push_back(row->id);
    return ids;
}

void drawList(Frame& frame, const Rect& area, ViewState& state) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    frame.canvas.fillRect(area, p.field);

    const std::vector<const Row*> rows = shownRows(frame.snapshot, state);
    const float header_height = sizes.header_height;
    const float row_height = sizes.row_height;
    const float rows_height = header_height + static_cast<float>(rows.size()) * row_height;
    // The bars lie over the content, so where there is one, the columns or the rows make room for it.
    float total = 0;
    bool wider = false;
    const auto fit = [&](float gutter) {
        state.column_widths = columnWidths(state.columns, area.width - gutter, sizes);
        total = 0;
        for (const float width : state.column_widths) total += width;
        // Widths that are meant to add up to what there is can miss it by a rounding error, which is no reason for a
        // bar.
        wider = total > area.width - gutter + 0.5F;
    };
    fit(0);
    float gutter = 0;
    if (rows_height + (wider ? sizes.scrollbar_width : 0) > area.height) {
        gutter = sizes.scrollbar_width;
        fit(gutter);
    }
    const float below = wider ? sizes.scrollbar_width : 0;

    // Each view keeps where it was scrolled to.
    ScrollState& scroll = state.history ? state.history_scroll : state.folder_scroll[state.folder];
    const ScrollArea scrolling{.id = {.kind = "list", .key = state.history ? std::string() : state.folder},
                               .view = area,
                               .content_width = wider ? total + gutter : area.width,
                               .content_height = rows_height + below,
                               .state = &scroll,
                               .row = row_height};
    const float below_header = area.height - header_height - below;
    state.page_rows = static_cast<size_t>(std::max(1.0F, std::floor(below_header / row_height)));
    if (std::exchange(state.reveal_focus, false)) {
        const std::optional<Uuid> focus = state.selection.focus();
        const auto found = std::ranges::find_if(rows, [&focus](const Row* row) { return row->id == focus; });
        if (found != rows.end()) {
            // Rows scroll under the header, so the row has to be below it and above the lower edge.
            const float top = static_cast<float>(found - rows.begin()) * row_height;
            scroll.y = std::min(std::max(scroll.y, top + row_height - below_header), top);
        }
    }
    frame.addScroll(scrolling);

    Edges edges{};
    edges[0] = area.x - scroll.x;
    for (size_t i = 0; i < kColumnCount; ++i) edges[i + 1] = edges[i] + state.column_widths[i];
    const Rect body{.x = area.x,
                    .y = area.y + header_height,
                    .width = area.width,
                    .height = std::max(0.0F, area.height - header_height)};

    frame.pushClip(area);
    frame.pushClip(body);
    const auto first = std::min(rows.size(), static_cast<size_t>(scroll.y / row_height));
    const auto last = std::min(rows.size(), static_cast<size_t>(std::ceil((scroll.y + body.height) / row_height)));
    for (size_t i = first; i < last; ++i) {
        const Row& row = *rows[i];
        const Rect rect{.x = edges[0],
                        .y = body.y + static_cast<float>(i) * row_height - scroll.y,
                        .width = total,
                        .height = row_height};
        ElementId id{.kind = "row", .key = row.id.text()};
        const bool selected = state.selection.contains(row.id);
        parts::rowBackground(frame, rect, id, selected);
        // Added before the cells, so that the tooltip of a name that is cut lies above the row.
        frame.add({.id = std::move(id), .rect = rect, .role = Role::ListItem, .name = row.name, .selected = selected});
        drawRow(frame, row, rect, edges, selected);
        // The ring tells which of several selected rows has the focus, and where it is when nothing is selected.
        if (state.selection.focus() == row.id && (state.selection.size() > 1 || !selected)) {
            parts::focusRing(frame, rect);
        }
    }
    frame.popClip();
    drawHeader(frame, {.x = edges[0], .y = area.y, .width = total, .height = header_height}, edges);

    // An empty folder says what to do; an empty History says nothing.
    if (rows.empty() && !state.history) {
        const TextLayout& layout = frame.text.get(
                frame.snapshot.translator->text("gui-list-empty"), frame.look.body,
                {.kind = TextLimit::Kind::Wrap, .width = std::max(0.0F, body.width - 2 * sizes.space_6)});
        frame.canvas.drawText(
                layout,
                {.x = body.x + (body.width - layout.width()) / 2, .y = body.y + (body.height - layout.height()) / 2},
                p.muted);
    }
    frame.popClip();
    parts::scrollBars(frame, scrolling);
}

void onList(const ElementId& id, ViewState& state, const Snapshot& snapshot, bool shift, bool ctrl) {
    if (id.kind != "row") return;
    const std::optional<Uuid> row = Uuid::parse(id.key);
    if (!row) return;
    const std::vector<Uuid> rows = shownIds(snapshot, state);
    if (shift) {
        state.selection.extendTo(rows, *row);
    } else if (ctrl) {
        state.selection.toggle(rows, *row);
    } else {
        state.selection.click(rows, *row);
    }
}

void onListRight(const ElementId& id, ViewState& state, const Snapshot& snapshot) {
    if (id.kind != "row") return;
    const std::optional<Uuid> row = Uuid::parse(id.key);
    if (row) state.selection.rightClick(shownIds(snapshot, state), *row);
}

}  // namespace dwso
