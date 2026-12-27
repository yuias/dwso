#include "ui/dialogs/delete.h"

#include <algorithm>
#include <unordered_set>

#include "contract/intent.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "ui/parts.h"

namespace dwso {
namespace {

// At most this many names are listed; the rest is counted.
constexpr size_t kNamesShown = 8;
constexpr size_t kDeleteButton = 1;

// The names in a box with one row for each, and a last row that counts those that are not listed.
Block nameList(const tokens::Sizes& sizes, std::vector<DeleteEntry> shown, std::string more) {
    const size_t rows = shown.size() + (more.empty() ? 0 : 1);
    const float height = static_cast<float>(rows) * sizes.row_height + 2 * sizes.hairline;
    return {.height = height,
            .draw = [shown = std::move(shown), more = std::move(more)](Frame& frame, const Rect& rect) {
                const tokens::Palette& p = frame.look.palette;
                const tokens::Sizes& s = frame.look.sizes;
                frame.canvas.fillRect(rect, p.field, s.radius_md);
                frame.canvas.strokeRect(rect, p.border, s.hairline, s.radius_md);
                const float left = rect.x + s.hairline + s.space_3;
                const float name = left + s.icon_size + s.space_3;
                const float right = rect.x + rect.width - s.hairline - s.space_3;
                Rect row{.x = name, .y = rect.y + s.hairline, .width = right - name, .height = s.row_height};
                for (const DeleteEntry& entry : shown) {
                    parts::icon(frame, parts::statusIcon(entry.status),
                                {.x = left + s.icon_size / 2, .y = row.y + row.height / 2},
                                parts::statusColor(frame.look, entry.status));
                    parts::tippedText(frame, {.kind = "delete-name", .key = entry.id.text()}, entry.name,
                                      frame.look.body, p.text, row);
                    row.y += row.height;
                }
                parts::text(frame, more, frame.look.body, p.muted, row);
            }};
}

}  // namespace

std::vector<DeleteEntry> DeleteDialog::present(const Snapshot& snapshot) const {
    std::unordered_set<std::string> ids;
    for (const DeleteEntry& entry : entries_) ids.insert(entry.id.text());
    std::unordered_set<std::string> found;
    for (const FolderEntry& folder : snapshot.folders) {
        for (const Row& row : folder.rows) {
            if (const std::string id = row.id.text(); ids.contains(id)) found.insert(id);
        }
    }
    std::vector<DeleteEntry> left;
    std::ranges::copy_if(entries_, std::back_inserter(left),
                         [&found](const DeleteEntry& entry) { return found.contains(entry.id.text()); });
    return left;
}

DialogView DeleteDialog::view(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    std::vector<DeleteEntry> shown = present(frame.snapshot);
    const size_t count = shown.size();
    const std::string number = std::to_string(count);
    std::string more;
    if (count > kNamesShown) {
        more = t.text("gui-delete-more", {{"count", std::to_string(count - kNamesShown)}});
        shown.resize(kNamesShown);
    }
    return {.title = count == 1 ? t.text("confirm-delete-single")
                                : t.text("confirm-delete-multiple", {{"count", number}}),
            .body = {nameList(frame.look.sizes, std::move(shown), std::move(more)),
                     paragraph(frame, width, t.text(count == 1 ? "gui-delete-note-one" : "gui-delete-note"))},
            .buttons = {{.label = t.text("dialog-choice-cancel")},
                        {.label = t.text("gui-cmd-delete"), .primary = true}},
            .default_button = kDeleteButton};
}

After DeleteDialog::press(size_t button, DialogContext& context) {
    if (button != kDeleteButton) return After::Close;
    std::vector<Uuid> targets;
    for (const DeleteEntry& entry : present(context.snapshot)) targets.push_back(entry.id);
    if (!targets.empty()) context.host.send(intent::Delete{.targets = std::move(targets)});
    return After::Close;
}

After DeleteDialog::onSnapshot(const Snapshot& snapshot) {
    return present(snapshot).empty() ? After::Close : After::Stay;
}

DialogView DeleteAllDialog::view(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    const auto folder = std::ranges::find(frame.snapshot.folders, folder_, &FolderEntry::id);
    // It closes when the folder is gone, so there is one.
    if (folder == frame.snapshot.folders.end()) return {};
    const std::string count = std::to_string(folder->rows.size());
    return {.title = t.text("gui-delete-all-title", {{"folder", folder->name}}),
            .body = {paragraph(frame, width, t.text("gui-delete-all-note", {{"count", count}}))},
            .buttons = {{.label = t.text("dialog-choice-cancel")},
                        {.label = t.text("gui-delete-all-button", {{"count", count}}), .primary = true}},
            .default_button = kDeleteButton};
}

After DeleteAllDialog::press(size_t button, DialogContext& context) {
    if (button == kDeleteButton && onSnapshot(context.snapshot) == After::Stay) {
        context.host.send(intent::DeleteFolderTasks{.folder = folder_});
    }
    return After::Close;
}

After DeleteAllDialog::onSnapshot(const Snapshot& snapshot) {
    const auto folder = std::ranges::find(snapshot.folders, folder_, &FolderEntry::id);
    return folder == snapshot.folders.end() || folder->rows.empty() ? After::Close : After::Stay;
}

}  // namespace dwso
