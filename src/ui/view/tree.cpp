#include "ui/view/tree.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "ui/look_icons.h"
#include "ui/parts.h"

namespace dwso {
namespace {

struct TreeRow {
    ElementId id;
    IconName icon;
    std::string name;
    size_t count;
    bool selected;
    bool dropping;  // a drag from another program is over the row
    std::string tooltip;
};

void drawRow(Frame& frame, const Rect& rect, TreeRow row) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    if (row.dropping) {
        // An opaque fill, so that the text keeps its contrast; the bar of a selected row stays.
        frame.canvas.fillRect(rect, p.drop_target);
        if (row.selected) {
            frame.canvas.fillRect({.x = rect.x, .y = rect.y, .width = sizes.selection_bar, .height = rect.height},
                                  p.accent);
        }
    } else {
        parts::rowBackground(frame, rect, row.id, row.selected);
    }

    const float start = rect.x + sizes.pane_padding;
    parts::icon(frame, row.icon, {.x = start + sizes.icon_size / 2, .y = rect.y + rect.height / 2},
                row.selected ? p.text : p.muted);
    // The count at the end, then the name in what is left.
    const float name_left = start + sizes.icon_size + sizes.cell_gap;
    const float end = rect.x + rect.width - sizes.pane_padding;
    const Rect count = parts::text(frame, std::to_string(row.count), frame.look.body, p.muted,
                                   {.x = name_left, .y = rect.y, .width = end - name_left, .height = rect.height},
                                   parts::Align::End);
    parts::text(frame, row.name, frame.look.body, p.text,
                {.x = name_left, .y = rect.y, .width = count.x - sizes.cell_gap - name_left, .height = rect.height});

    if (row.dropping) parts::dropOutline(frame, rect);
    frame.add({.id = std::move(row.id),
               .rect = rect,
               .role = Role::TreeItem,
               .name = std::move(row.name),
               .selected = row.selected,
               .tooltip = std::move(row.tooltip)});
}

}  // namespace

void drawTree(Frame& frame, const Rect& area, ViewState& state) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    frame.canvas.fillRect(area, frame.look.palette.surface);
    parts::paneTitle(frame, {.x = area.x, .y = area.y, .width = area.width, .height = sizes.header_height},
                     t.text("gui-folders"));

    const Rect view{.x = area.x,
                    .y = area.y + sizes.header_height,
                    .width = area.width,
                    .height = std::max(0.0F, area.height - sizes.header_height)};
    const size_t rows = frame.snapshot.folders.size() + 1;
    const ScrollArea scroll{.id = {.kind = "tree"},
                            .view = view,
                            .content_width = view.width,
                            .content_height = static_cast<float>(rows) * sizes.row_height,
                            .state = &state.tree_scroll,
                            .row = sizes.row_height};
    if (std::exchange(state.reveal_node, false)) {
        const auto folder = std::ranges::find(frame.snapshot.folders, state.folder, &FolderEntry::id);
        const auto index = state.history ? frame.snapshot.folders.size()
                                         : static_cast<size_t>(folder - frame.snapshot.folders.begin());
        const float top = static_cast<float>(index) * sizes.row_height;
        state.tree_scroll.y = std::min(std::max(state.tree_scroll.y, top + sizes.row_height - view.height), top);
    }
    frame.addScroll(scroll);
    // A bar lies over the content, so the rows make room for it where there is one.
    const float width = view.width - (scroll.content_height > view.height ? sizes.scrollbar_width : 0);
    Rect row{.x = view.x, .y = view.y - state.tree_scroll.y, .width = width, .height = sizes.row_height};

    frame.pushClip(view);
    for (const FolderEntry& folder : frame.snapshot.folders) {
        drawRow(frame, row,
                {.id = {.kind = "folder", .key = folder.id},
                 .icon = IconName::Folder,
                 .name = folder.name,
                 .count = folder.rows.size(),
                 .selected = !state.history && state.folder == folder.id,
                 .dropping = state.drop && state.drop->on_row && state.drop->folder == folder.id,
                 .tooltip = folder.save_path});
        row.y += row.height;
    }
    drawRow(frame, row,
            {.id = {.kind = "history"},
             .icon = IconName::History,
             .name = t.text("gui-history"),
             .count = frame.snapshot.history.size(),
             .selected = state.history,
             .dropping = false,
             .tooltip = {}});
    frame.popClip();
    parts::scrollBars(frame, scroll);
}

void onTree(const ElementId& id, ViewState& state, const Snapshot& snapshot, WindowHost& host) {
    if (id.kind == "history") {
        state.showHistory();
        return;
    }
    if (id.kind != "folder" || (!state.history && state.folder == id.key)) return;
    // The snapshot can have changed since the frame that was clicked.
    if (std::ranges::find(snapshot.folders, id.key, &FolderEntry::id) == snapshot.folders.end()) return;
    state.showFolder(id.key);
    host.send(intent::SelectFolder{.folder = id.key});
}

void stepTree(Step step, ViewState& state, const Snapshot& snapshot, WindowHost& host) {
    // The folders, then History.
    const std::vector<FolderEntry>& folders = snapshot.folders;
    const auto last = static_cast<ptrdiff_t>(folders.size());
    const auto found = std::ranges::find(folders, state.folder, &FolderEntry::id);
    const ptrdiff_t at = state.history ? last : found == folders.end() ? 0 : found - folders.begin();
    ptrdiff_t to = 0;
    if (step.kind == Step::Kind::Last) to = last;
    if (step.kind == Step::Kind::Rows) to = std::clamp<ptrdiff_t>(at + step.rows, 0, last);
    if (to == at) return;
    state.reveal_node = true;
    if (to == last) {
        state.showHistory();
        return;
    }
    const std::string& folder = folders[static_cast<size_t>(to)].id;
    state.showFolder(folder);
    host.send(intent::SelectFolder{.folder = folder});
}

}  // namespace dwso
