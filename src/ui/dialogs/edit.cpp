#include "ui/dialogs/edit.h"

#include <iterator>

#include "contract/intent.h"
#include "front/delete_form.h"
#include "ui/parts.h"

namespace dwso {
namespace {

constexpr size_t kSaveButton = 1;

}  // namespace

EditDialog::EditDialog(FieldHost& host, std::vector<Uuid> targets, const DownloadTask& focused, const Translator& t)
    : targets_(std::move(targets)),
      name_{.field = TextField(host)},
      path_{.field = TextField(host)},
      referrer_{.field = TextField(host)} {
    EditStart start = editStart(focused, targets_.size());
    nameable_ = start.nameable;
    headers_ = std::move(start.headers);

    const auto fill = [this](Value& value, std::string_view text) {
        value.field.setText(text);
        // As the field has it, which leaves out what it cannot hold.
        value.before = value.field.text();
        value.field.select(value.before.size(), value.before.size());
        value.field.setOnChange([this] { problem_.reset(); });
    };
    fill(name_, start.name);
    fill(path_, start.path);
    fill(referrer_, start.referrer);
    name_.field.setEnabled(nameable_);
    referrer_.field.setPlaceholder(t.text("gui-referrer-by-policy"));
}

void EditDialog::setStyle(const Look& look) {
    for (Value* value : {&name_, &path_, &referrer_}) value->field.setStyle(look.body);
}

DialogView EditDialog::view(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    const bool single = targets_.size() == 1;
    std::vector<Block> body;
    const auto add = [&body](std::vector<Block> blocks) {
        body.insert(body.end(), std::make_move_iterator(blocks.begin()), std::make_move_iterator(blocks.end()));
    };
    if (single) {
        add(fieldBlocks(
                frame, width,
                {.id = {.kind = "edit-name"},
                 .label = t.text("gui-edit-file-name"),
                 .field = &name_.field,
                 .message = problem_ == EditProblem::Name ? t.text("dialog-item-edit-invalid-filename") : std::string(),
                 .tooltip = nameable_ ? std::string() : t.text("gui-edit-name-locked")}));
    }
    add(fieldBlocks(frame, width,
                    {.id = {.kind = "edit-path"},
                     .label = t.text("dialog-item-edit-save-path"),
                     .field = &path_.field,
                     .message = problem_ == EditProblem::SavePath ? t.text("gui-edit-path-empty") : std::string()}));
    add(fieldBlocks(frame, width,
                    {.id = {.kind = "edit-referrer"},
                     .label = t.text("dialog-item-edit-referrer"),
                     .field = &referrer_.field}));
    if (single && !headers_.empty()) {
        body.push_back({.gap = frame.look.sizes.space_5,
                        .height = frame.look.sizes.leading_md,
                        .draw = [label = t.text("gui-edit-other-headers")](Frame& in, const Rect& rect) {
                            parts::text(in, label, in.look.body, in.look.palette.muted, rect);
                        }});
        for (size_t i = 0; i < headers_.size(); ++i) {
            body.push_back(fact(frame, headers_[i].first, headers_[i].first, headers_[i].second, true));
            if (i == 0) body.back().gap = frame.look.sizes.space_2;
        }
    }
    return {.title = single ? t.text("dialog-item-edit")
                            : t.text("dialog-item-edit-multi", {{"count", std::to_string(targets_.size())}}),
            .body = std::move(body),
            .buttons = {{.label = t.text("dialog-choice-cancel")}, {.label = t.text("gui-save"), .primary = true}},
            .default_button = kSaveButton};
}

After EditDialog::press(size_t button, DialogContext& context) {
    if (button != kSaveButton) return After::Close;
    // The referrer needs no check: a field takes no control character.
    const auto changed = [](const Value& value) { return changedText(value.field.text(), value.before); };
    intent::EditItems items{.targets = stillQueued(targets_, context.snapshot), .referrer = changed(referrer_)};
    if (nameable_) items.filename = changed(name_);
    problem_ = editProblem(items.filename, path_.field.text());
    if (problem_) {
        wanted_ = ElementId{.kind = problem_ == EditProblem::Name ? "edit-name" : "edit-path"};
        return After::Stay;
    }
    items.save_path = changed(path_);
    if (!items.targets.empty() && (items.save_path || items.referrer || items.filename)) {
        context.host.send(std::move(items));
    }
    return After::Close;
}

After EditDialog::onSnapshot(const Snapshot& snapshot) {
    return stillQueued(targets_, snapshot).empty() ? After::Close : After::Stay;
}

}  // namespace dwso
