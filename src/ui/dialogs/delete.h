#ifndef DWSO_UI_DIALOGS_DELETE_H_
#define DWSO_UI_DIALOGS_DELETE_H_

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "model/task.h"
#include "ui/dialog.h"

// The two questions before a delete. A delete moves downloads to History, where Undo can get them back.

namespace dwso {

// A download as the list of the dialog shows it.
struct DeleteEntry {
    Uuid id{};
    std::string name{};
    DownloadStatus status = DownloadStatus::Pending;
};

// Delete of the selected downloads. They are fixed when the dialog opens; those that are gone meanwhile are left out,
// and the dialog closes with the last one.
class DeleteDialog final : public Dialog {
public:
    // In the order of the list.
    explicit DeleteDialog(std::vector<DeleteEntry> entries) : entries_(std::move(entries)) {}

    DialogView view(Frame& frame, float width) override;
    After press(size_t button, DialogContext& context) override;
    After onSnapshot(const Snapshot& snapshot) override;

private:
    // Those that are still in a folder.
    std::vector<DeleteEntry> present(const Snapshot& snapshot) const;

    std::vector<DeleteEntry> entries_;
};

// Delete of every download of one folder. The core deletes what the folder holds when the button is pressed, so the
// dialog shows what it holds now.
class DeleteAllDialog final : public Dialog {
public:
    explicit DeleteAllDialog(std::string folder) : folder_(std::move(folder)) {}

    DialogView view(Frame& frame, float width) override;
    After press(size_t button, DialogContext& context) override;
    After onSnapshot(const Snapshot& snapshot) override;

private:
    std::string folder_;
};

}  // namespace dwso

#endif  // DWSO_UI_DIALOGS_DELETE_H_
