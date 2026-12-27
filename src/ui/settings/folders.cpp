#include "ui/settings/folders.h"

#include <algorithm>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

#include "contract/intent.h"
#include "contract/snapshot.h"
#include "contract/translator.h"
#include "model/header_rules.h"
#include "ui/look_icons.h"
#include "ui/parts.h"
#include "ui/settings/form.h"
#include "ui/settings/settings_dialog.h"

namespace dwso {
namespace {

constexpr size_t kCancelButton = 0;
constexpr size_t kDeleteButton = 1;
// How many script files the list of a folder shows before it scrolls.
constexpr size_t kScriptRows = 3;
// `.settings-folders`, the column of the list, and `.setting-slot`, the column at the end of a row.
constexpr float kListWidth = 24 * kChWidth;
constexpr float kSlotWidth = 10 * kChWidth;

}  // namespace

DeleteFolderDialog::DeleteFolderDialog(std::string folder, std::string name)
    : folder_(std::move(folder)), name_(std::move(name)) {}

DialogView DeleteFolderDialog::view(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    const auto found = std::ranges::find(frame.snapshot.folders, folder_, &FolderEntry::id);
    const size_t count = found == frame.snapshot.folders.end() ? 0 : found->rows.size();
    const std::string note = count > 0 ? t.text("gui-delete-folder-note", {{"count", std::to_string(count)}})
                                       : t.text("gui-delete-folder-note-empty");
    return {.title = t.text("confirm-delete-folder", {{"name", name_}}),
            .body = {paragraph(frame, width, note)},
            .buttons = {{.label = t.text("dialog-choice-cancel"), .primary = true},
                        {.label = t.text("gui-delete-folder")}},
            .default_button = kCancelButton};
}

After DeleteFolderDialog::press(size_t button, DialogContext& context) {
    if (button == kDeleteButton) context.host.send(intent::DeleteFolder{.folder = folder_});
    return After::Close;
}

After DeleteFolderDialog::onSnapshot(const Snapshot& snapshot) {
    const bool there = std::ranges::find(snapshot.folders, folder_, &FolderEntry::id) != snapshot.folders.end();
    return there ? After::Stay : After::Close;
}

After DeleteFolderDialog::onEvent(const UiEvent& event, DialogContext& /*context*/) {
    const auto* const deleted = std::get_if<ui_event::FolderDeleted>(&event);
    return deleted != nullptr && deleted->id == folder_ ? After::Close : After::Stay;
}

const Folder* SettingsDialog::folder(const std::string& id) const {
    const auto found = draft_.config().folders.find(id);
    return found == draft_.config().folders.end() ? nullptr : &found->second;
}

void SettingsDialog::editFolder(const std::string& id, const std::function<void(Folder&)>& edit) {
    if (folder(id) == nullptr) return;
    edit(draft_.edit().folders.at(id));
}

std::vector<std::string> SettingsDialog::folderIds() const {
    std::vector<std::pair<std::string, std::string>> named;
    for (const auto& [id, shown] : draft_.config().folders) {
        const auto opened = draft_.original().folders.find(id);
        named.emplace_back(opened == draft_.original().folders.end() ? shown.name : opened->second.name, id);
    }
    std::ranges::sort(named);
    std::vector<std::string> ids;
    ids.reserve(named.size());
    for (auto& [name, id] : named) ids.push_back(std::move(id));
    return ids;
}

bool SettingsDialog::isDefaultFolder(const std::string& id) const {
    const auto opened = draft_.original().folders.find(id);
    return opened != draft_.original().folders.end() && opened->second.name == kDefaultFolderName;
}

size_t SettingsDialog::folderScripts(const std::string& id) const {
    const Folder* const shown = folder(id);
    if (shown == nullptr) return 0;
    // A folder that names script files of its own and no switch runs them as an enabled one does, so they are shown.
    if (!shown->scripts_enabled) return shown->script_files ? 1 : 0;
    return *shown->scripts_enabled ? 1 : 2;
}

bool SettingsDialog::appScript(const std::string& file) const {
    const auto& files = draft_.config().scripts.files;
    const auto found = files.find(file);
    // A file that is not listed is on.
    return found == files.end() || found->second;
}

bool SettingsDialog::folderScript(const std::string& id, const std::string& file) const {
    const Folder* const shown = folder(id);
    if (shown != nullptr && shown->script_files) {
        if (const auto found = shown->script_files->find(file); found != shown->script_files->end()) {
            return found->second;
        }
    }
    return appScript(file);
}

void SettingsDialog::setFolderScript(const std::string& id, const std::string& file, bool on) {
    // The folder keeps only what differs from the application, so that the other files follow a change there.
    const bool differs = on != appScript(file);
    editFolder(id, [&](Folder& edited) {
        std::map<std::string, bool> files = edited.script_files.value_or(std::map<std::string, bool>{});
        if (differs) {
            files.insert_or_assign(file, on);
        } else {
            files.erase(file);
        }
        edited.script_files.reset();
        if (!files.empty()) edited.script_files = std::move(files);
        // Without a file of its own the folder would be an inherited one, and the list would go away under the pointer.
        if (!edited.script_files && !edited.scripts_enabled) edited.scripts_enabled = true;
    });
}

const Referrer& SettingsDialog::folderReferrer(const std::string& id) const {
    const Folder* const shown = folder(id);
    return shown != nullptr && shown->referrer ? *shown->referrer : draft_.config().download.referrer;
}

bool SettingsDialog::ownLimit(const std::string& id) const {
    const Folder* const shown = folder(id);
    // A text that was typed stays in its box, also when it is no number.
    return (shown != nullptr && shown->max_concurrent) ||
           draft_.typed({.kind = Number::Kind::FolderLimit, .folder = id});
}

void SettingsDialog::inherit(const Cell& cell) {
    if (cell.setting == Setting::FolderLimit) {
        draft_.inherit({.kind = Number::Kind::FolderLimit, .folder = cell.folder});
        return;
    }
    editFolder(cell.folder, [&cell](Folder& edited) {
        if (cell.setting == Setting::FolderAgent) {
            edited.user_agent.reset();
        } else {
            edited.referrer.reset();
        }
    });
}

bool SettingsDialog::clickOther(const ElementId& id, DialogContext& context) {
    if (id.kind == "reload-scripts") {
        notice_.reset();
        context.host.send(intent::ReloadScripts{});
        // So that the list of the files is read again too.
        context.host.send(intent::OpenSettings{});
    } else if (id.kind == "script") {
        const bool on = !appScript(id.key);
        draft_.edit().scripts.files.insert_or_assign(id.key, on);
    } else if (id.kind == "folder-script") {
        // The key is that of the folder, a slash and the name of the file.
        if (folder(folder_) != nullptr && id.key.starts_with(folder_ + "/")) {
            const std::string file = id.key.substr(folder_.size() + 1);
            setFolderScript(folder_, file, !folderScript(folder_, file));
        }
    } else if (id.kind == "folder-new") {
        context.host.send(intent::CreateFolder{});
    } else if (id.kind == "folder-delete") {
        if (const auto opened = draft_.original().folders.find(folder_); opened != draft_.original().folders.end()) {
            asked_ = std::make_unique<DeleteFolderDialog>(folder_, opened->second.name);
        }
    } else if (id.kind == "folder-limit-inherit") {
        inherit({.setting = Setting::FolderLimit, .folder = id.key});
    } else if (id.kind == "folder-agent-inherit") {
        inherit({.setting = Setting::FolderAgent, .folder = id.key});
    } else if (id.kind == "folder-referrer-inherit") {
        inherit({.setting = Setting::FolderReferrer, .folder = id.key});
    } else {
        return false;
    }
    return true;
}

void SettingsDialog::drawFolders(Frame& frame, const Rect& area) {
    const tokens::Sizes& sizes = frame.look.sizes;
    // The shown folder stays the same one while others come and go.
    if (folder(folder_) == nullptr) {
        const std::vector<std::string> ids = folderIds();
        folder_ = ids.empty() ? std::string() : ids.front();
        script_list_scroll_ = {};
    }
    const float side = std::min(kListWidth, area.width / 2);
    drawFolderList(frame, {.x = area.x, .y = area.y, .width = side, .height = area.height});
    const float x = area.x + side + sizes.space_6;
    drawFolderEditor(frame, {.x = x, .y = area.y, .width = area.x + area.width - x, .height = area.height});
}

void SettingsDialog::drawFolderList(Frame& frame, const Rect& area) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const std::vector<std::string> ids = folderIds();
    const ElementId list_id{.kind = "folder-list"};
    const Rect list{.x = area.x,
                    .y = area.y,
                    .width = area.width,
                    .height = std::max(0.0F, area.height - sizes.control_height - sizes.space_3)};
    frame.canvas.fillRect(list, p.field, sizes.radius_md);
    // The list as a whole takes the focus, and lies below its rows.
    frame.add({.id = list_id, .rect = list, .role = Role::Pane, .name = t.text("gui-folders"), .tab_stop = true});

    const Rect view{.x = list.x + sizes.hairline,
                    .y = list.y + sizes.hairline + sizes.space_1,
                    .width = list.width - 2 * sizes.hairline,
                    .height = std::max(0.0F, list.height - 2 * (sizes.hairline + sizes.space_1))};
    const float content = static_cast<float>(ids.size()) * sizes.row_height;
    if (std::exchange(reveal_folder_, false)) {
        const auto at = static_cast<float>(std::ranges::find(ids, folder_) - ids.begin());
        const float top = at * sizes.row_height;
        folder_list_scroll_.y = std::min(std::max(folder_list_scroll_.y, top + sizes.row_height - view.height), top);
    }
    const ScrollArea scroll{.id = {.kind = "folder-list-scroll"},
                            .view = view,
                            .content_width = view.width,
                            .content_height = content,
                            .state = &folder_list_scroll_,
                            .row = sizes.row_height};
    frame.addScroll(scroll);
    frame.pushClip(view);
    float y = view.y - folder_list_scroll_.y;
    for (const std::string& id : ids) {
        const Folder& shown = *folder(id);
        const std::string name = shown.name.empty() ? id : shown.name;
        const bool selected = id == folder_;
        const ElementId row_id{.kind = "folder-row", .key = id};
        const Rect row{.x = view.x, .y = y, .width = view.width, .height = sizes.row_height};
        y += sizes.row_height;
        parts::rowBackground(frame, row, row_id, selected);
        const float start = row.x + sizes.pane_padding;
        parts::icon(frame, IconName::Folder, {.x = start + sizes.icon_size / 2, .y = row.y + row.height / 2},
                    selected ? p.text : p.muted);
        const float left = start + sizes.icon_size + sizes.cell_gap;
        frame.add({.id = row_id, .rect = row, .role = Role::ListItem, .name = name, .selected = selected});
        parts::tippedText(
                frame, {.kind = "folder-row-name", .key = id}, name, frame.look.body, p.text,
                {.x = left, .y = row.y, .width = row.x + row.width - sizes.pane_padding - left, .height = row.height});
        if (selected && frame.ringed(list_id)) parts::focusRing(frame, row);
    }
    frame.popClip();
    parts::scrollBars(frame, scroll);
    frame.canvas.strokeRect(list, p.border, sizes.hairline, sizes.radius_md);

    const float half = (area.width - sizes.space_3) / 2;
    const float bottom = area.y + area.height - sizes.control_height;
    parts::textButton(frame, {.kind = "folder-new"},
                      {.x = area.x, .y = bottom, .width = half, .height = sizes.control_height}, t.text("gui-new"),
                      false, !pending_);
    parts::textButton(frame, {.kind = "folder-delete"},
                      {.x = area.x + area.width - half, .y = bottom, .width = half, .height = sizes.control_height},
                      t.text("gui-cmd-delete"), false, !pending_ && !folder_.empty() && !isDefaultFolder(folder_));
}

void SettingsDialog::drawFolderEditor(Frame& frame, const Rect& area) {
    if (folder(folder_) == nullptr) return;
    const Translator& t = *frame.snapshot.translator;
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;

    struct Line {
        Cell cell;
        std::string label{};  // none for the list of the script files, which belongs to the row above it
        std::string message{};
        float height = 0;
    };
    std::vector<Line> lines;
    std::vector<form::Label> labels;
    for (const Info& found : infos()) {
        if (found.tab != Tab::Folders || found.setting == Setting::FolderReferrerCustom) continue;
        const Cell cell{.setting = found.setting, .folder = folder_};
        const std::string label = t.text(found.label);
        labels.push_back({.text = label});
        lines.push_back({.cell = cell, .label = label, .message = messageAt(cell, t)});
        if (found.setting == Setting::FolderScripts && folderScripts(folder_) == 1) lines.push_back({.cell = cell});
    }

    const float list_height =
            static_cast<float>(std::clamp<size_t>(script_files_.size(), 1, kScriptRows)) * sizes.control_height +
            2 * (sizes.hairline + sizes.space_1);
    const float headers_height =
            static_cast<float>(std::max<size_t>(1, folder(folder_)->default_headers.size())) * sizes.control_height;
    const float label_width = form::labelColumn(frame, labels);
    float control_width = area.width - label_width - sizes.space_5;
    const auto measure = [&] {
        float height = 0;
        for (Line& line : lines) {
            line.height = line.label.empty() ? list_height : form::rowHeight(frame, control_width, line.message);
            if (line.cell.setting == Setting::FolderHeaders) line.height = std::max(line.height, headers_height);
            height += line.height + (height == 0 ? 0 : sizes.space_3);
        }
        return height;
    };
    float content = measure();
    // The controls keep clear of the bar while it shows.
    if (content > area.height) {
        control_width -= sizes.scrollbar_width + sizes.space_3;
        content = measure();
    }

    // The column at the end of the rows, as wide as the widest of what it holds.
    const std::string inherited = t.text("gui-inherited");
    const std::string back = t.text("gui-inherit");
    const float slot_width = std::max({kSlotWidth, frame.text.get(inherited, frame.look.small_text).width(),
                                       parts::textButtonWidth(frame, back)});

    ScrollState& scroll = scroll_[static_cast<size_t>(Tab::Folders)];
    if (reveal_) {
        float top = 0;
        for (const Line& line : lines) {
            if (line.cell == *reveal_) {
                scroll.y = std::min(std::max(scroll.y, top + line.height - area.height), top);
                break;
            }
            top += line.height + sizes.space_3;
        }
        reveal_.reset();
    }
    const ScrollArea view{.id = {.kind = "settings-scroll", .key = std::to_string(static_cast<int>(Tab::Folders))},
                          .view = area,
                          .content_width = area.width,
                          .content_height = content,
                          .state = &scroll,
                          .row = sizes.control_height + sizes.space_3};
    frame.addScroll(view);
    frame.pushClip(area);
    float y = area.y - scroll.y;
    for (const Line& line : lines) {
        const float at = y;
        y += line.height + sizes.space_3;
        // What comes before the slot at the end of the row.
        const float fields_x = area.x + label_width + sizes.space_5;
        const float fields_width = std::max(0.0F, control_width - slot_width - sizes.space_3);
        if (line.label.empty()) {
            drawScriptList(frame, {.x = fields_x, .y = at, .width = fields_width, .height = line.height});
            continue;
        }
        const Rect row{
                .x = area.x, .y = at, .width = label_width + sizes.space_5 + control_width, .height = line.height};
        const Rect control = form::row(frame, row, label_width, {.text = line.label}, line.message,
                                       info(line.cell.setting).name, {});
        if (line.cell.setting == Setting::FolderHeaders) {
            drawHeaders(frame, {.x = control.x, .y = control.y, .width = control.width, .height = headers_height});
            continue;
        }
        drawControl(frame, {.x = control.x, .y = control.y, .width = fields_width, .height = control.height}, line.cell,
                    !line.message.empty());

        // The slot says where the value comes from, or takes it back to the application.
        const Folder& shown = *folder(folder_);
        std::string_view kind;
        bool own = false;
        if (line.cell.setting == Setting::FolderLimit) {
            kind = "folder-limit-inherit";
            own = ownLimit(folder_);
        } else if (line.cell.setting == Setting::FolderAgent) {
            kind = "folder-agent-inherit";
            own = shown.user_agent.has_value();
        } else if (line.cell.setting == Setting::FolderReferrer) {
            kind = "folder-referrer-inherit";
            own = shown.referrer.has_value();
        } else {
            continue;
        }
        const Rect slot{.x = control.x + control.width - slot_width,
                        .y = control.y,
                        .width = slot_width,
                        .height = control.height};
        if (own) {
            parts::textButton(frame, {.kind = kind, .key = folder_}, slot, back, false, !pending_,
                              t.text("gui-inherit-tip"));
        } else {
            parts::text(frame, inherited, frame.look.small_text, p.muted, slot);
        }
    }
    frame.popClip();
    parts::scrollBars(frame, view);
}

void SettingsDialog::drawScriptList(Frame& frame, const Rect& area) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    frame.canvas.fillRect(area, p.field, sizes.radius_md);
    const Rect view{.x = area.x + sizes.hairline,
                    .y = area.y + sizes.hairline + sizes.space_1,
                    .width = area.width - 2 * sizes.hairline,
                    .height = area.height - 2 * (sizes.hairline + sizes.space_1)};
    const float content = static_cast<float>(script_files_.size()) * sizes.control_height;
    const ScrollArea scroll{.id = {.kind = "folder-script-scroll", .key = folder_},
                            .view = view,
                            .content_width = view.width,
                            .content_height = content,
                            .state = &script_list_scroll_,
                            .row = sizes.control_height};
    // Only a list that can move takes the wheel from the editor around it.
    const bool scrolls = content > view.height;
    if (scrolls) frame.addScroll(scroll);
    frame.pushClip(view);
    if (script_files_.empty()) {
        parts::text(frame, t.text("settings-scripts-none"), frame.look.body, p.muted,
                    {.x = view.x + sizes.space_3,
                     .y = view.y,
                     .width = view.width - 2 * sizes.space_3,
                     .height = sizes.control_height});
    }
    float y = view.y - (scrolls ? script_list_scroll_.y : 0);
    for (const std::string& file : script_files_) {
        const ElementId id{.kind = "folder-script", .key = folder_ + "/" + file};
        const Rect row{.x = view.x, .y = y, .width = view.width, .height = sizes.control_height};
        y += sizes.control_height;
        if (frame.hovered(id)) frame.canvas.fillRect(row, p.hover);
        const float start = row.x + sizes.space_3;
        // The whole row is the box for the pointer.
        parts::checkBox(frame, id, {.x = start, .y = row.y, .width = sizes.check_size, .height = row.height},
                        folderScript(folder_, file), file, !pending_);
        const float left = start + sizes.check_size + sizes.space_3;
        parts::tippedText(
                frame, {.kind = "folder-script-name", .key = file}, file, frame.look.body, p.text,
                {.x = left, .y = row.y, .width = row.x + row.width - sizes.space_3 - left, .height = row.height});
    }
    frame.popClip();
    if (scrolls) parts::scrollBars(frame, scroll);
    frame.canvas.strokeRect(area, p.border, sizes.hairline, sizes.radius_md);
}

void SettingsDialog::drawHeaders(Frame& frame, const Rect& area) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const std::map<std::string, std::string>& headers = folder(folder_)->default_headers;
    frame.canvas.fillRect(area, p.well, sizes.radius_md);
    // The values get at least half of the width, so that a long name does not push them out.
    float name_width = 0;
    for (const auto& [name, value] : headers) {
        name_width = std::max(name_width, frame.text.get(name, frame.look.body).width());
    }
    name_width = std::min(name_width + 1, (area.width - 2 * sizes.space_3 - sizes.space_5) / 2);
    float y = area.y;
    for (const auto& [name, value] : headers) {
        // A value that is a secret is in no text and no name of an element.
        const std::string shown(shownHeaderValue(name, value));
        const Rect row{.x = area.x + sizes.space_3,
                       .y = y,
                       .width = area.width - 2 * sizes.space_3,
                       .height = sizes.control_height};
        y += sizes.control_height;
        const std::string key = folder_ + "/" + name;
        frame.add({.id = {.kind = "header", .key = key}, .rect = row, .role = Role::Text, .name = name + ": " + shown});
        parts::tippedText(frame, {.kind = "header-name", .key = key}, name, frame.look.body, p.text,
                          {.x = row.x, .y = row.y, .width = name_width, .height = row.height});
        const float start = row.x + name_width + sizes.space_5;
        parts::tippedText(frame, {.kind = "header-value", .key = key}, shown, frame.look.body, p.muted,
                          {.x = start, .y = row.y, .width = row.x + row.width - start, .height = row.height});
    }
}

}  // namespace dwso
