#ifndef DWSO_TUI_DIALOGS_EDIT_H_
#define DWSO_TUI_DIALOGS_EDIT_H_

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "front/edit_form.h"
#include "model/task.h"
#include "tui/dialogs/dialog.h"

// The dialog that changes the save path and the referrer of one or several downloads. What the core refuses, such as a
// change of a running download, is told by the notice after Save.

namespace dwso::tui {

class EditDialog final : public Dialog {
public:
    // `targets` are the downloads that Save changes, and `focused` the one of them whose values the fields show.
    EditDialog(std::vector<Uuid> targets, const DownloadTask& focused);

    DialogContent content(const Snapshot& snapshot, std::string_view undo_key) const override;
    After press(size_t button, DialogContext& context) override;
    After onSnapshot(const Snapshot& snapshot) override;
    void edited() override { problem_.reset(); }

private:
    size_t buttonCount() const override { return 2; }
    size_t defaultButton() const override { return 1; }

    std::vector<Uuid> targets_;
    // What the fields showed when the dialog opened, which tells whether they were changed.
    std::string path_before_{};
    std::string referrer_before_{};
    std::vector<std::pair<std::string, std::string>> headers_{};  // the others, with what may be shown of their values
    std::optional<EditProblem> problem_{};
};

}  // namespace dwso::tui

#endif  // DWSO_TUI_DIALOGS_EDIT_H_
