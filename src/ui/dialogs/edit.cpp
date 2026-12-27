#include "ui/dialogs/edit.h"

#include <algorithm>
#include <iterator>
#include <set>

#include "base/lowercase.h"
#include "base/utf.h"
#include "contract/intent.h"
#include "model/header_rules.h"
#include "model/naming.h"
#include "model/task_edit.h"
#include "ui/parts.h"

namespace dwso {
namespace {

constexpr size_t kSaveButton = 1;

}  // namespace

std::optional<std::string> EditDialog::Value::changed() const {
    const std::string_view now = trimWhiteSpace(field.text());
    if (now == trimWhiteSpace(before)) return std::nullopt;
    return std::string(now);
}

EditDialog::EditDialog(FieldHost& host, std::vector<Uuid> targets, const DownloadTask& focused, const Translator& t)
    : targets_(std::move(targets)),
      name_{.field = TextField(host)},
      path_{.field = TextField(host)},
      referrer_{.field = TextField(host)},
      nameable_(targets_.size() == 1 && neverStarted(focused)) {
    std::string referrer;
    std::vector<std::pair<std::string, std::string>> sorted;  // by the name without regard to case
    for (const auto& [name, value] : focused.headers) {
        std::string lower = toLowercase(name);
        if (lower == "referer") {
            referrer = value;
        } else {
            sorted.emplace_back(std::move(lower), name);
        }
    }
    std::ranges::sort(sorted);
    for (const auto& [lower, name] : sorted) {
        // Every text of a value comes from here, so that a secret one is in none.
        headers_.emplace_back(name, shownHeaderValue(name, focused.headers.at(name)));
    }

    const auto fill = [this](Value& value, std::string_view text) {
        value.field.setText(text);
        // As the field has it, which leaves out what it cannot hold.
        value.before = value.field.text();
        value.field.select(value.before.size(), value.before.size());
        value.field.setOnChange([this] { problem_.reset(); });
    };
    fill(name_, focused.filename);
    fill(path_, focused.save_path);
    fill(referrer_, referrer);
    name_.field.setEnabled(nameable_);
    referrer_.field.setPlaceholder(t.text("gui-referrer-by-policy"));
}

void EditDialog::setStyle(const Look& look) {
    for (Value* value : {&name_, &path_, &referrer_}) value->field.setStyle(look.body);
}

std::vector<Uuid> EditDialog::present(const Snapshot& snapshot) const {
    const std::set<Uuid> wanted(targets_.begin(), targets_.end());
    std::set<Uuid> found;
    for (const FolderEntry& folder : snapshot.folders) {
        for (const Row& row : folder.rows) {
            if (wanted.contains(row.id)) found.insert(row.id);
        }
    }
    std::vector<Uuid> left;
    std::ranges::copy_if(targets_, std::back_inserter(left), [&found](const Uuid& id) { return found.contains(id); });
    return left;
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
                 .message = problem_ == Problem::Name ? t.text("dialog-item-edit-invalid-filename") : std::string(),
                 .tooltip = nameable_ ? std::string() : t.text("gui-edit-name-locked")}));
    }
    add(fieldBlocks(frame, width,
                    {.id = {.kind = "edit-path"},
                     .label = t.text("dialog-item-edit-save-path"),
                     .field = &path_.field,
                     .message = problem_ == Problem::SavePath ? t.text("gui-edit-path-empty") : std::string()}));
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
    intent::EditItems items{.targets = present(context.snapshot), .referrer = referrer_.changed()};
    if (nameable_) items.filename = name_.changed();
    problem_.reset();
    if (items.filename && (items.filename->empty() || sanitizeFilename(*items.filename) != *items.filename)) {
        problem_ = Problem::Name;
        wanted_ = ElementId{.kind = "edit-name"};
    } else if (trimWhiteSpace(path_.field.text()).empty()) {
        problem_ = Problem::SavePath;
        wanted_ = ElementId{.kind = "edit-path"};
    }
    if (problem_) return After::Stay;
    items.save_path = path_.changed();
    if (!items.targets.empty() && (items.save_path || items.referrer || items.filename)) {
        context.host.send(std::move(items));
    }
    return After::Close;
}

After EditDialog::onSnapshot(const Snapshot& snapshot) {
    return present(snapshot).empty() ? After::Close : After::Stay;
}

}  // namespace dwso
