#include "ui/dialogs/add.h"

#include <iterator>

#include "base/utf.h"
#include "contract/intent.h"
#include "contract/snapshot.h"
#include "contract/translator.h"

namespace dwso {
namespace {

constexpr size_t kCancelButton = 0;
constexpr size_t kAddButton = 1;
constexpr size_t kRangeButton = 2;

}  // namespace

AddDialog::AddDialog(FieldHost& host, std::string folder, std::string folder_name)
    : folder_(std::move(folder)), folder_name_(std::move(folder_name)), url_(host), referrer_(host) {
    // A message goes with the next edit.
    url_.setOnChange([this] {
        problem_.reset();
        range_ = rangeOf(url_.text());
    });
    referrer_.setOnChange([this] { problem_.reset(); });
}

void AddDialog::setStyle(const Look& look) {
    url_.setStyle(look.body);
    referrer_.setStyle(look.body);
}

std::vector<Block> AddDialog::fields(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    std::string message;
    if (problem_ == AddProblem::Url) message = t.text("dialog-add-download-invalid-url");
    if (problem_ == AddProblem::Range) message = t.text("dialog-add-download-invalid-range");
    std::string hint;
    if (range_ && range_->count > 0) {
        hint = t.text("gui-add-range-hint",
                      {{"count", std::to_string(range_->count)}, {"first", range_->first}, {"last", range_->last}});
    }
    std::vector<Block> blocks = fieldBlocks(frame, width,
                                            {.id = {.kind = "add-url"},
                                             .label = t.text("dialog-add-download-url"),
                                             .field = &url_,
                                             .message = std::move(message),
                                             .hint = std::move(hint)});
    std::vector<Block> referrer = fieldBlocks(
            frame, width,
            {.id = {.kind = "add-referrer"}, .label = t.text("dialog-add-download-referrer"), .field = &referrer_});
    blocks.insert(blocks.end(), std::make_move_iterator(referrer.begin()), std::make_move_iterator(referrer.end()));
    return blocks;
}

std::vector<Block> AddDialog::preview(Frame& frame, float width) const {
    const Translator& t = *frame.snapshot.translator;
    std::vector<Block> blocks{fact(frame, "url", t.text("dialog-add-download-url"), asked_->url)};
    const PreviewText text = previewText(t, asked_->url, asked_->answer);
    if (!text.waiting.empty()) blocks.push_back(paragraph(frame, width, text.waiting, true));
    if (!text.note.empty()) blocks.push_back(note(frame, width, text.note));
    for (const PreviewText::Fact& one : text.facts) blocks.push_back(fact(frame, one.key, one.name, one.value));
    return blocks;
}

DialogView AddDialog::view(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    // A URL with a range makes "Add as range" the default; "Add" takes the URL as it is.
    const bool ranged = !asked_ && range_;
    DialogView view{.title = asked_ ? t.text("gui-preview-title") : t.text("gui-add-title", {{"folder", folder_name_}}),
                    .body = asked_ ? preview(frame, width) : fields(frame, width),
                    .buttons = {{.label = t.text("dialog-choice-cancel")},
                                {.label = t.text("dialog-choice-add"), .primary = !ranged}},
                    .default_button = kAddButton};
    if (ranged) {
        view.buttons.push_back({.label = t.text("gui-add-range"), .primary = true});
        view.default_button = kRangeButton;
    }
    return view;
}

After AddDialog::press(size_t button, DialogContext& context) {
    if (button == kCancelButton) return After::Close;
    if (asked_) {
        // What was asked for, whether or not it has been answered.
        context.host.send(intent::Add{.url = asked_->url, .referrer = asked_->referrer, .folder = folder_});
        return After::Close;
    }
    const bool expand = button == kRangeButton;
    const std::string url(trimWhiteSpace(url_.text()));
    const std::string referrer(trimWhiteSpace(referrer_.text()));
    // The referrer needs no check: a field takes no control character.
    problem_ = addProblem(url, expand);
    if (problem_) {
        wanted_ = ElementId{.kind = "add-url"};
        return After::Stay;
    }
    if (asksPreview(expand, context.snapshot.skip_preview)) {
        asked_ = Asked{.request = ++context.requests, .url = url, .referrer = referrer};
        bodyScroll() = {};
        context.host.send(
                intent::Preview{.request = asked_->request, .url = url, .referrer = referrer, .folder = folder_});
        return After::Stay;
    }
    context.host.send(intent::Add{.url = url, .referrer = referrer, .expand = expand, .folder = folder_});
    return After::Close;
}

After AddDialog::onEvent(const UiEvent& event, DialogContext& /*context*/) {
    const auto* const answer = std::get_if<ui_event::Previewed>(&event);
    if (answer != nullptr && asked_ && answer->request == asked_->request) asked_->answer = answer->result;
    return After::Stay;
}

}  // namespace dwso
