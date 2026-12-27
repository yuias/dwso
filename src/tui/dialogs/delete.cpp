#include "tui/dialogs/delete.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "contract/intent.h"
#include "contract/translator.h"
#include "front/command.h"

namespace dwso::tui {
namespace {

constexpr size_t kDeleteButton = 1;

// Where Undo has no key, nothing says how to get them back with one.
void addUndo(DialogContent& content, const Translator& t, std::string_view undo_key) {
    if (!undo_key.empty()) content.body.emplace_back(DialogText{.text = t.text("tui-undo-key", {{"key", undo_key}})});
}

}  // namespace

DialogContent DeleteDialog::content(const Snapshot& snapshot, std::string_view undo_key) const {
    const Translator& t = *snapshot.translator;
    const std::vector<DeleteEntry> present = presentEntries(entries_, snapshot);
    const size_t count = present.size();
    DialogContent content{.title = count == 1 ? t.text("confirm-delete-single")
                                              : t.text("confirm-delete-multiple", {{"count", std::to_string(count)}}),
                          .buttons = {t.text("dialog-choice-cancel"), t.text("gui-cmd-delete")}};
    for (size_t i = 0; i < std::min(count, kNamesShown); ++i) {
        content.body.emplace_back(DialogName{.name = present[i].name});
    }
    if (count > kNamesShown) {
        content.body.emplace_back(
                DialogText{.text = t.text("gui-delete-more", {{"count", std::to_string(count - kNamesShown)}}),
                           .tone = DialogText::Tone::Muted});
    }
    content.body.emplace_back(DialogGap{});
    content.body.emplace_back(DialogText{.text = t.text("tui-moves-to-history")});
    addUndo(content, t, undo_key);
    return content;
}

After DeleteDialog::press(size_t button, DialogContext& context) {
    if (button != kDeleteButton) return After::Close;
    std::vector<Uuid> targets;
    for (const DeleteEntry& entry : presentEntries(entries_, context.snapshot)) targets.push_back(entry.id);
    if (!targets.empty()) context.host.send(intent::Delete{.targets = std::move(targets)});
    return After::Close;
}

After DeleteDialog::onSnapshot(const Snapshot& snapshot) {
    return presentEntries(entries_, snapshot).empty() ? After::Close : After::Stay;
}

DialogContent DeleteAllDialog::content(const Snapshot& snapshot, std::string_view undo_key) const {
    const Translator& t = *snapshot.translator;
    const auto folder = std::ranges::find(snapshot.folders, folder_, &FolderEntry::id);
    // It closes when the folder is gone, so there is one.
    if (folder == snapshot.folders.end()) return {};
    const std::string count = std::to_string(folder->rows.size());
    DialogContent content{
            .title = t.text("gui-delete-all-title", {{"folder", folder->name}}),
            .body = {DialogText{.text = t.text("tui-delete-all-note", {{"count", count}})}},
            .buttons = {t.text("dialog-choice-cancel"), t.text("gui-delete-all-button", {{"count", count}})}};
    addUndo(content, t, undo_key);
    return content;
}

After DeleteAllDialog::press(size_t button, DialogContext& context) {
    if (button == kDeleteButton && onSnapshot(context.snapshot) == After::Stay) {
        context.host.send(intent::DeleteFolderTasks{.folder = folder_});
    }
    return After::Close;
}

After DeleteAllDialog::onSnapshot(const Snapshot& snapshot) {
    return canRunIn(folder_, Command::DeleteFolderTasks, snapshot) ? After::Stay : After::Close;
}

}  // namespace dwso::tui
