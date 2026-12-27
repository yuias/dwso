#include "tui/dialogs/add.h"

#include <cstddef>
#include <string>
#include <utility>
#include <variant>

#include "base/utf.h"
#include "contract/intent.h"
#include "contract/translator.h"

namespace dwso::tui {
namespace {

constexpr size_t kUrlField = 0;
constexpr size_t kReferrerField = 1;
constexpr size_t kCancelButton = 0;
constexpr size_t kRangeButton = 2;

}  // namespace

AddDialog::AddDialog(std::string folder, std::string folder_name)
    : folder_(std::move(folder)), folder_name_(std::move(folder_name)) {
    fields_.resize(2);
}

DialogContent AddDialog::content(const Snapshot& snapshot, std::string_view /*undo_key*/) const {
    const Translator& t = *snapshot.translator;
    DialogContent content{.buttons = {t.text("dialog-choice-cancel"), t.text("dialog-choice-add")}};
    if (asked_) {
        content.title = t.text("gui-preview-title");
        content.body.emplace_back(DialogFact{.name = t.text("dialog-add-download-url"), .value = asked_->url});
        const PreviewText text = previewText(t, asked_->url, asked_->answer);
        if (!text.waiting.empty()) {
            content.body.emplace_back(DialogText{.text = text.waiting, .tone = DialogText::Tone::Muted});
        }
        if (!text.note.empty()) content.body.emplace_back(DialogText{.text = text.note});
        for (const PreviewText::Fact& fact : text.facts) {
            content.body.emplace_back(DialogFact{.name = fact.name, .value = fact.value});
        }
        return content;
    }

    content.title = t.text("gui-add-title", {{"folder", folder_name_}});
    DialogField url{.label = t.text("dialog-add-download-url"), .field = kUrlField};
    if (problem_ == AddProblem::Url) url.message = t.text("dialog-add-download-invalid-url");
    if (problem_ == AddProblem::Range) url.message = t.text("dialog-add-download-invalid-range");
    if (range_ && range_->count > 0) {
        url.hint = t.text("gui-add-range-hint",
                          {{"count", std::to_string(range_->count)}, {"first", range_->first}, {"last", range_->last}});
    }
    content.body.emplace_back(std::move(url));
    content.body.emplace_back(DialogGap{});
    content.body.emplace_back(DialogField{.label = t.text("dialog-add-download-referrer"), .field = kReferrerField});
    if (range_) content.buttons.push_back(t.text("gui-add-range"));
    return content;
}

After AddDialog::press(size_t button, DialogContext& context) {
    if (button == kCancelButton) return After::Close;
    if (asked_) {
        // What was asked for, whether or not it has been answered.
        context.host.send(intent::Add{.url = asked_->url, .referrer = asked_->referrer, .folder = folder_});
        return After::Close;
    }
    const bool expand = button == kRangeButton;
    const std::string url(trimWhiteSpace(fields_[kUrlField].text()));
    const std::string referrer(trimWhiteSpace(fields_[kReferrerField].text()));
    // The referrer needs no check: a field takes no control character.
    problem_ = addProblem(url, expand);
    if (problem_) {
        focusField(kUrlField);
        return After::Stay;
    }
    if (asksPreview(expand, context.snapshot.skip_preview)) {
        asked_ = Asked{.request = ++context.requests, .url = url, .referrer = referrer};
        top_ = 0;
        context.host.send(
                intent::Preview{.request = asked_->request, .url = url, .referrer = referrer, .folder = folder_});
        return After::Stay;
    }
    context.host.send(intent::Add{.url = url, .referrer = referrer, .expand = expand, .folder = folder_});
    return After::Close;
}

void AddDialog::onEvent(const UiEvent& event) {
    const auto* const answer = std::get_if<ui_event::Previewed>(&event);
    if (answer != nullptr && asked_ && answer->request == asked_->request) asked_->answer = answer->result;
}

void AddDialog::edited() {
    // A message goes with the next edit.
    problem_.reset();
    range_ = rangeOf(fields_[kUrlField].text());
}

}  // namespace dwso::tui
