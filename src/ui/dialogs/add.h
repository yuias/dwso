#ifndef DWSO_UI_DIALOGS_ADD_H_
#define DWSO_UI_DIALOGS_ADD_H_

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "contract/event.h"
#include "ui/dialog.h"
#include "ui/text_field.h"

// The dialog that adds one URL, or what a range in it writes out. With the preview on, Add asks the server about the
// URL first and shows what it says before anything is added.

namespace dwso {

class AddDialog final : public Dialog {
public:
    // The downloads go to the folder with the key `folder`, also when another one is shown meanwhile.
    AddDialog(FieldHost& host, std::string folder, std::string folder_name);

    DialogView view(Frame& frame, float width) override;
    After press(size_t button, DialogContext& context) override;
    After onEvent(const UiEvent& event, DialogContext& context) override;
    std::optional<ElementId> takeFocus() override { return std::exchange(wanted_, std::nullopt); }
    void setStyle(const Look& look) override;

private:
    enum class Problem { Url, Range };

    // What a range such as `[1-10]` in the URL writes out.
    struct Range {
        size_t count = 0;  // 0: it cannot be written out
        std::string first{};
        std::string last{};
    };

    // The preview that was asked for. From then on the dialog shows this URL, and Add adds it.
    struct Asked {
        uint64_t request = 0;
        std::string url{};
        std::string referrer{};
        std::optional<std::expected<PreviewInfo, std::string>> answer{};
    };

    // Of the text of the URL field, after each change: a range can have a thousand URLs.
    void readRange();
    std::vector<Block> fields(Frame& frame, float width);
    std::vector<Block> preview(Frame& frame, float width) const;

    std::string folder_;
    std::string folder_name_;
    TextField url_;
    TextField referrer_;
    std::optional<Range> range_{};
    std::optional<Problem> problem_{};
    std::optional<Asked> asked_{};
    std::optional<ElementId> wanted_{ElementId{.kind = "add-url"}};
};

}  // namespace dwso

#endif  // DWSO_UI_DIALOGS_ADD_H_
