#include "tui/dialogs/edit.h"

#include <cstddef>
#include <string>
#include <utility>

#include "contract/translator.h"
#include "front/delete_form.h"

namespace dwso::tui {
namespace {

constexpr size_t kPathField = 0;
constexpr size_t kReferrerField = 1;
constexpr size_t kSaveButton = 1;

}  // namespace

EditDialog::EditDialog(std::vector<Uuid> targets, const DownloadTask& focused) : targets_(std::move(targets)) {
    EditStart start = editStart(focused, targets_.size());
    headers_ = std::move(start.headers);
    fields_.resize(2);
    fields_[kPathField].insert(start.path);
    fields_[kReferrerField].insert(start.referrer);
    // As the fields have them, which leave out what they cannot hold.
    path_before_ = fields_[kPathField].text();
    referrer_before_ = fields_[kReferrerField].text();
    focus_ = kReferrerField;
}

DialogContent EditDialog::content(const Snapshot& snapshot, std::string_view /*undo_key*/) const {
    const Translator& t = *snapshot.translator;
    const bool single = targets_.size() == 1;
    DialogField path{.label = t.text("dialog-item-edit-save-path"), .field = kPathField};
    if (problem_ == EditProblem::SavePath) path.message = t.text("gui-edit-path-empty");
    DialogContent content{
            .title = single ? t.text("dialog-item-edit")
                            : t.text("dialog-item-edit-multi", {{"count", std::to_string(targets_.size())}}),
            .body = {std::move(path), DialogGap{},
                     DialogField{.label = t.text("dialog-item-edit-referrer"),
                                 .field = kReferrerField,
                                 .placeholder = t.text("gui-referrer-by-policy")}},
            .buttons = {t.text("dialog-choice-cancel"), t.text("gui-save")}};
    if (single && !headers_.empty()) {
        content.body.emplace_back(DialogGap{});
        content.body.emplace_back(
                DialogText{.text = t.text("gui-edit-other-headers"), .tone = DialogText::Tone::Muted});
        for (const auto& [name, value] : headers_) {
            content.body.emplace_back(DialogText{.text = name + ": " + value, .tone = DialogText::Tone::Muted});
        }
    }
    return content;
}

After EditDialog::press(size_t button, DialogContext& context) {
    if (button != kSaveButton) return After::Close;
    EditSave save = editSave(stillQueued(targets_, context.snapshot), std::nullopt,
                             {.now = fields_[kPathField].text(), .before = path_before_},
                             {.now = fields_[kReferrerField].text(), .before = referrer_before_});
    problem_ = save.problem;
    if (problem_) {
        focusField(kPathField);
        return After::Stay;
    }
    if (save.send) context.host.send(std::move(*save.send));
    return After::Close;
}

After EditDialog::onSnapshot(const Snapshot& snapshot) {
    return stillQueued(targets_, snapshot).empty() ? After::Close : After::Stay;
}

}  // namespace dwso::tui
