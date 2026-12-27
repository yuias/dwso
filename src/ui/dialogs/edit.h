#ifndef DWSO_UI_DIALOGS_EDIT_H_
#define DWSO_UI_DIALOGS_EDIT_H_

#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "model/task.h"
#include "ui/dialog.h"
#include "ui/text_field.h"

// The dialog that changes the save path and the referrer of one or several downloads, and the file name of one that has
// not started. What the core refuses, such as a change of a running download, is told by the notice after Save.

namespace dwso {

class EditDialog final : public Dialog {
public:
    // `targets` are the downloads that Save changes, and `focused` the one of them whose values the fields show.
    EditDialog(FieldHost& host, std::vector<Uuid> targets, const DownloadTask& focused, const Translator& t);

    DialogView view(Frame& frame, float width) override;
    After press(size_t button, DialogContext& context) override;
    After onSnapshot(const Snapshot& snapshot) override;
    std::optional<ElementId> takeFocus() override { return std::exchange(wanted_, std::nullopt); }
    void setStyle(const Look& look) override;

private:
    enum class Problem { Name, SavePath };

    // A field with what it showed when the dialog opened, which tells whether it was changed.
    struct Value {
        TextField field;
        std::string before{};

        // The text without the white space around it, when that differs from what was there.
        std::optional<std::string> changed() const;
    };

    // The targets that are still in a folder.
    std::vector<Uuid> present(const Snapshot& snapshot) const;

    std::vector<Uuid> targets_;
    Value name_;
    Value path_;
    Value referrer_;
    bool nameable_ = false;                                       // one target, which has not started
    std::vector<std::pair<std::string, std::string>> headers_{};  // the others, with what may be shown of their values
    std::optional<Problem> problem_{};
    std::optional<ElementId> wanted_{ElementId{.kind = "edit-referrer"}};
};

}  // namespace dwso

#endif  // DWSO_UI_DIALOGS_EDIT_H_
