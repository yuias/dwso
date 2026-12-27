#ifndef DWSO_TUI_DIALOGS_ADD_H_
#define DWSO_TUI_DIALOGS_ADD_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

#include "contract/event.h"
#include "front/add_form.h"
#include "tui/dialogs/dialog.h"

// The dialog that adds one URL, or what a range in it writes out. With the preview on, Add asks the server about the
// URL first and shows what it says before anything is added.

namespace dwso::tui {

class AddDialog final : public Dialog {
public:
    // The downloads go to the folder with the key `folder`, also when another one is shown meanwhile.
    AddDialog(std::string folder, std::string folder_name);

    DialogContent content(const Snapshot& snapshot, std::string_view undo_key) const override;
    After press(size_t button, DialogContext& context) override;
    void onEvent(const UiEvent& event) override;
    void edited() override;

private:
    // The preview that was asked for. From then on the dialog shows this URL, and Add adds it.
    struct Asked {
        uint64_t request = 0;
        std::string url{};
        std::string referrer{};
        std::optional<std::expected<PreviewInfo, std::string>> answer{};
    };

    size_t fieldCount() const override { return asked_ ? 0 : fields_.size(); }
    size_t buttonCount() const override { return ranged() ? 3 : 2; }
    // A URL with a range makes "Add as range" the default; "Add" takes the URL as it is.
    size_t defaultButton() const override { return ranged() ? 2 : 1; }
    bool ranged() const { return !asked_ && range_.has_value(); }

    std::string folder_;
    std::string folder_name_;
    // Read after each change of the URL and not for each frame: a range can have a thousand URLs.
    std::optional<RangeFacts> range_{};
    std::optional<AddProblem> problem_{};
    std::optional<Asked> asked_{};
};

}  // namespace dwso::tui

#endif  // DWSO_TUI_DIALOGS_ADD_H_
