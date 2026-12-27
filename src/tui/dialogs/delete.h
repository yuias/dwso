#ifndef DWSO_TUI_DIALOGS_DELETE_H_
#define DWSO_TUI_DIALOGS_DELETE_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "front/delete_form.h"
#include "tui/dialogs/dialog.h"

// The two questions before a delete. A delete moves downloads to History, where Undo can get them back.

namespace dwso::tui {

// Delete of the selected downloads. They are fixed when the dialog opens; those that are gone meanwhile are left out,
// and the dialog closes with the last one.
class DeleteDialog final : public Dialog {
public:
    // In the order of the list.
    explicit DeleteDialog(std::vector<DeleteEntry> entries) : entries_(std::move(entries)) {}

    DialogContent content(const Snapshot& snapshot, std::string_view undo_key) const override;
    After press(size_t button, DialogContext& context) override;
    After onSnapshot(const Snapshot& snapshot) override;

private:
    size_t buttonCount() const override { return 2; }
    size_t defaultButton() const override { return 1; }

    std::vector<DeleteEntry> entries_;
};

// Delete of every download of one folder. The core deletes what the folder holds when the button is pressed, so the
// dialog shows what it holds now.
class DeleteAllDialog final : public Dialog {
public:
    explicit DeleteAllDialog(std::string folder) : folder_(std::move(folder)) {}

    DialogContent content(const Snapshot& snapshot, std::string_view undo_key) const override;
    After press(size_t button, DialogContext& context) override;
    After onSnapshot(const Snapshot& snapshot) override;

private:
    size_t buttonCount() const override { return 2; }
    size_t defaultButton() const override { return 1; }

    std::string folder_;
};

}  // namespace dwso::tui

#endif  // DWSO_TUI_DIALOGS_DELETE_H_
