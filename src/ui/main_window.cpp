#include "ui/main_window.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <variant>

#include "contract/notice.h"
#include "contract/translator.h"
#include "ui/dialogs/add.h"
#include "ui/dialogs/delete.h"
#include "ui/dialogs/edit.h"
#include "ui/dialogs/quit.h"
#include "ui/keys.h"
#include "ui/parts.h"
#include "ui/text_field.h"
#include "ui/view/bars.h"
#include "ui/view/details.h"
#include "ui/view/list.h"
#include "ui/view/log.h"
#include "ui/view/title.h"
#include "ui/view/toolbar.h"
#include "ui/view/tree.h"

namespace dwso {
namespace {

constexpr std::chrono::milliseconds kTooltipDelay{500};
constexpr float kTooltipWidth = 500;
// From the pointer down to the tooltip, so that the cursor does not cover it.
constexpr float kCursorHeight = 20;

}  // namespace

MainWindow::MainWindow(WindowHost& host, bool system_dark, ProgramInfo program)
    : host_(host), system_dark_(system_dark), program_(std::move(program)), text_(host.textSystem()), state_(host) {
    // Rows that the search hides leave the selection.
    state_.search.setOnChange([this] {
        reconcileSelection();
        reportFocus();
    });
    state_.limit_box.setAlignRight(true);
    state_.limit_box.setSelectsOnEntry(true);
    makeCurrentLook(false);
}

void MainWindow::setLayout(const WindowLayout& layout) {
    state_.panes = layout.panes;
    state_.columns = layout.columns;
    host_.requestRedraw();
}

void MainWindow::onEvent(const UiEvent& event) {
    if (const auto* changed = std::get_if<ui_event::SnapshotChanged>(&event)) {
        takeSnapshot(changed->snapshot);
    } else if (std::holds_alternative<ui_event::Quit>(event)) {
        host_.closeWindow();
        return;
    } else {
        if (const auto* noticed = std::get_if<ui_event::Noticed>(&event)) {
            showNotice(noticed->notice);
            // A limit that was refused makes no new snapshot, so the box must not go on showing it.
            if (std::holds_alternative<notice::Failed>(noticed->notice) && state_.sent_limit) {
                state_.sent_limit.reset();
                if (snapshot_ && !state_.limit_box.focused()) restoreLimit(state_, *snapshot_);
            }
        } else if (const auto* applied = std::get_if<ui_event::SettingsApplied>(&event)) {
            // The dialog was cancelled while the answer was on its way. What was refused is still to be told.
            const bool awaited = settings_ != nullptr && settings_->pending() == applied->request;
            if (!awaited && applied->refusal) showNotice(notice::Failed{.refusal = applied->refusal->refusal});
        }
        for (size_t i = 0; i < dialogs_.size(); ++i) {
            DialogContext context = dialogContext();
            if (dialogs_[i].dialog->onEvent(event, context) == After::Close) {
                closeDialogs(i);
                break;
            }
        }
        followList();
        if (const auto* read = std::get_if<ui_event::SettingsRead>(&event)) {
            if (std::exchange(settings_wanted_, false) && dialogs_.empty()) {
                openSettings(read->config, read->script_files);
            }
        } else if (const auto* created = std::get_if<ui_event::FolderCreated>(&event)) {
            // Another dialog that is open is not replaced.
            if (std::exchange(folder_wanted_, false) && dialogs_.empty()) {
                openSettings(created->config, created->script_files);
                if (settings_ != nullptr) {
                    DialogContext context = dialogContext();
                    settings_->onEvent(event, context);
                }
            }
        }
    }
    host_.requestRedraw();
}

void MainWindow::showNotice(Notice notice) {
    if (settings_ != nullptr) {
        settings_->notice(std::move(notice));
    } else {
        state_.notice = std::move(notice);
    }
}

void MainWindow::openSettings(const Config& config, const std::vector<std::string>& script_files) {
    if (!snapshot_) return;
    // The fonts are read once for the dialog.
    auto dialog = std::make_unique<SettingsDialog>(host_, config, host_.textSystem().families(), script_files);
    SettingsDialog* const opened = dialog.get();
    pushDialog(std::move(dialog));
    settings_ = opened;
}

void MainWindow::takeSnapshot(std::shared_ptr<const Snapshot> snapshot) {
    const std::shared_ptr<const Snapshot> before = std::exchange(snapshot_, std::move(snapshot));
    if (!before || before->gui != snapshot_->gui) makeCurrentLook(false);
    if (const Drawing drawing = snapshot_->gui.drawingChoice(); std::exchange(drawing_, drawing) != drawing) {
        if (const auto set = host_.setDrawing(drawing); !set) {
            showNotice(notice::DrawingFailed{.error = set.error()});
        }
    }
    if (!before || before->translator != snapshot_->translator) {
        state_.search.setPlaceholder(snapshot_->translator->text("gui-search-history"));
    }
    // The limit that was sent is shown until a snapshot has it, or another one: a limit that changed meanwhile wins.
    if (state_.sent_limit &&
        (snapshot_->limit == state_.sent_limit->value || snapshot_->limit != state_.sent_limit->from)) {
        state_.sent_limit.reset();
    }
    // What the user is typing is not touched.
    if (!state_.limit_box.focused()) restoreLimit(state_, *snapshot_);

    // The folder that was shown was deleted, or none was chosen yet.
    const std::vector<FolderEntry>& folders = snapshot_->folders;
    if (!folders.empty() && std::ranges::find(folders, state_.folder, &FolderEntry::id) == folders.end()) {
        const auto preferred = std::ranges::find_if(folders, &FolderEntry::is_default);
        const std::string& next = preferred == folders.end() ? folders.front().id : preferred->id;
        // History stays; only what is added from outside goes elsewhere.
        if (state_.history) {
            state_.folder = next;
        } else {
            state_.showFolder(next);
        }
        host_.send(intent::SelectFolder{.folder = next});
    }
    reconcileSelection();
    reportFocus();
    for (size_t i = 0; i < dialogs_.size(); ++i) {
        if (dialogs_[i].dialog->onSnapshot(*snapshot_) == After::Close) {
            closeDialogs(i);
            break;
        }
    }
    if (state_.edit_when_ready) {
        if (state_.edit_when_ready != state_.selection.focus()) {
            state_.edit_when_ready.reset();
        } else if (snapshot_->focused && snapshot_->focused->task.id == *state_.edit_when_ready) {
            state_.edit_when_ready.reset();
            if (canRun(Command::Edit, state_, *snapshot_)) openDialog(Command::Edit);
        }
    }
    syncTray();
}

void MainWindow::syncTray() {
    std::optional<TrayContent> wanted = trayWanted(*snapshot_, look_.dark);
    if (wanted != tray_) {
        tray_ = std::move(wanted);
        host_.setTray(tray_);
    }
    if (!tray_ && hidden_) show();
}

void MainWindow::close(CloseSource source) {
    // Before the first snapshot nothing is known, and there is nothing to lose.
    if (!snapshot_) {
        host_.closeWindow();
        return;
    }
    // Asking for the same again does not answer the question.
    if (quit_ != nullptr) return;
    const OnClose on_close = snapshot_->gui.onCloseChoice();
    // The notification area is another program, so it is asked only where the answer decides.
    const bool tray_ready = on_close == OnClose::Tray && source == CloseSource::WindowButton && host_.trayReady();
    switch (closeAction(on_close, inFlight(*snapshot_), source, tray_ready)) {
        case CloseAction::Quit: host_.closeWindow(); break;
        case CloseAction::Ask: {
            auto dialog = std::make_unique<QuitDialog>();
            const Dialog* const asked = dialog.get();
            pushDialog(std::move(dialog));
            quit_ = asked;
            // The question must be seen, and the request can come from the taskbar while the window is minimised.
            show();
            break;
        }
        case CloseAction::Hide: hide(); break;
    }
    host_.requestRedraw();
}

void MainWindow::hide() {
    // A dialog would wait for an answer that nobody sees, so it goes, with what was typed into it.
    closeMenu();
    if (!dialogs_.empty()) closeDialogs(0);
    settings_wanted_ = false;
    folder_wanted_ = false;
    state_.edit_when_ready.reset();
    state_.drop.reset();
    focusField(nullptr, false);
    captureLost();
    pointerLeave();
    settle();
    hidden_ = true;
    host_.hideWindow();
}

void MainWindow::show() {
    hidden_ = false;
    host_.showWindow();
}

void MainWindow::trayCommand(TrayCommand command) {
    switch (command) {
        case TrayCommand::Open: show(); break;
        case TrayCommand::ResumeAll: host_.send(intent::ResumeAll{}); break;
        case TrayCommand::PauseAll: host_.send(intent::PauseAll{}); break;
        // Without a question, because the window may be hidden.
        case TrayCommand::Quit: host_.closeWindow(); break;
        case TrayCommand::IconGone:
            // There is no other way back to a hidden window.
            if (hidden_) show();
            break;
    }
}

void MainWindow::reconcileSelection() {
    if (snapshot_) state_.selection.reconcile(shownIds(*snapshot_, state_));
}

void MainWindow::reportFocus() {
    if (const auto focus = state_.selection.takeFocusChange()) host_.send(intent::Focus{.id = *focus});
}

void MainWindow::makeCurrentLook(bool fonts_changed) {
    const Gui gui = snapshot_ ? snapshot_->gui : Gui{};
    look_ = makeLook(gui, system_dark_);
    const FontChoice fonts{.interface_family = gui.font_family, .log_family = gui.log_font_family};
    if (fonts_changed || fonts_ != fonts) {
        fonts_ = fonts;
        text_.clear();
        const std::vector<std::string> missing = host_.textSystem().setFonts(fonts);
        if (!missing.empty()) {
            std::string names = missing.front();
            for (size_t i = 1; i < missing.size(); ++i) names += ", " + missing[i];
            showNotice(notice::FontMissing{.name = std::move(names)});
        }
    }
    fitLines();
    state_.search.setStyle(look_.body);
    state_.limit_box.setStyle(look_.body);
    for (const OpenDialog& open : dialogs_) open.dialog->setStyle(look_);
    host_.requestRedraw();
}

// The tokens grow with the size of the font, which is enough for a font whose line is little higher than its size. A
// taller one, such as Meiryo UI, would be cut.
void MainWindow::fitLines() {
    const auto lineOf = [this](const TextStyle& style) {
        return std::ceil(host_.textSystem().createLayout("", style)->height());
    };
    const float line = lineOf(look_.body);
    tokens::Sizes& sizes = look_.sizes;
    for (float* height : {&sizes.menu_bar_height, &sizes.menu_bar_item_height, &sizes.control_height, &sizes.row_height,
                          &sizes.header_height, &sizes.summary_height, &sizes.status_bar_height, &sizes.tab_height,
                          &sizes.menu_item_height, &sizes.dialog_button_height, &sizes.leading_md}) {
        *height = std::max(*height, line);
    }
    // The title of a dialog has the height of its fields.
    sizes.dialog_control_height = std::max({sizes.dialog_control_height, line, lineOf(look_.title)});
    sizes.log_row_height = std::max(sizes.log_row_height, lineOf(look_.log));
}

void MainWindow::setSystemDark(bool dark) {
    if (dark == system_dark_) return;
    system_dark_ = dark;
    makeCurrentLook(false);
    if (snapshot_) syncTray();
}

void MainWindow::fontsChanged() { makeCurrentLook(true); }

void MainWindow::draw(Canvas& canvas, Rect window) {
    if (window != area_) {
        closeMenu();
        closeList();
    }
    area_ = window;
    const Snapshot nothing;
    const Snapshot& snapshot = snapshot_ ? *snapshot_ : nothing;
    Frame frame(canvas, text_, look_, snapshot, pointer_);
    const tokens::Palette& p = look_.palette;
    canvas.fillRect(window, p.frame);
    regions_ = regions(window, state_.panes, look_.sizes);
    title_zones_ = titleZonesOf(regions_.menu_bar, look_.sizes);
    frame.covered = menu_.has_value() || !dialogs_.empty();

    if (snapshot_) {
        title_zones_ = titleZonesOf(regions_.menu_bar, look_.sizes, menuBarLabels(frame));
        drawToolbar(frame, regions_.toolbar, state_);

        drawTree(frame, regions_.tree, state_);
        drawList(frame, regions_.list, state_);
        if (state_.drop && !state_.drop->on_row) parts::dropOutline(frame, regions_.list);
        drawSummary(frame, regions_.summary, state_);
        drawStatus(frame, regions_.status_bar, state_);
        if (regions_.details) drawDetails(frame, *regions_.details, state_);
        if (regions_.log) drawLog(frame, *regions_.log, state_);
        drawSplitters(frame);
        if (ring_) {
            // The search field shows its focus itself.
            if (pane_ == Pane::Tree) parts::focusRing(frame, regions_.tree);
            if (pane_ == Pane::List) parts::focusRing(frame, regions_.list);
            if (pane_ == Pane::Details && regions_.details) parts::focusRing(frame, *regions_.details);
            if (pane_ == Pane::Log && regions_.log) parts::focusRing(frame, *regions_.log);
        }
    }
    drawTitle(frame, title_zones_, shell_);
    const bool faint = !shell_.active || !dialogs_.empty();
    if (!menu_) drawMenuBar(frame, title_zones_.items, std::nullopt, faint);

    const float bar = regions_.menu_bar.height;
    const Rect below_title{.x = window.x, .y = window.y + bar, .width = window.width, .height = window.height - bar};
    layers_.assign(1, Layer{});
    bool reveal = false;
    for (size_t i = 0; i < dialogs_.size(); ++i) {
        OpenDialog& open = dialogs_[i];
        layers_.push_back({.elements = frame.elements().size(), .scrolls = frame.scrolls().size()});
        frame.covered = i + 1 < dialogs_.size() || open.dialog->list().has_value();
        frame.add({.id = {.kind = "beside"}, .rect = window, .role = Role::Pane, .name = "Beside"});
        if (const std::optional<ElementId> wanted = open.dialog->takeFocus()) {
            // The ring stays as it was, so that it follows Left and Right between the tabs.
            open.focus = {.id = wanted, .ring = open.focus.ring};
            reveal = true;
        }
        frame.ring = open.focus.ring ? open.focus.id : std::nullopt;
        open.default_button = drawDialog(frame, below_title, *open.dialog);
    }
    frame.ring.reset();
    list_layer_ = false;
    if (const std::optional<SelectList> list = dialogs_.empty() ? std::nullopt : dialogs_.back().dialog->list()) {
        if (const Element* const select =
                    findElement(frame.elements().subspan(layers_.back().elements), list->anchor)) {
            // Copied, because the list adds elements.
            const Rect anchor = select->rect;
            layers_.push_back({.elements = frame.elements().size(), .scrolls = frame.scrolls().size()});
            list_layer_ = true;
            frame.covered = false;
            frame.add({.id = {.kind = "beside"}, .rect = window, .role = Role::Pane, .name = "Beside"});
            drawSelectList(frame, below_title, anchor, *list->panel);
        } else {
            dialogs_.back().dialog->closeList();
        }
    }
    // With a dialog open this part of the bar moves the window.
    if (!dialogs_.empty()) title_zones_.items.clear();
    if (menu_) {
        layers_.push_back({.elements = frame.elements().size(), .scrolls = frame.scrolls().size()});
        frame.covered = false;
        // Nothing below is hovered or clicked. The items of the bar lie above it, so that they can be.
        frame.add({.id = {.kind = "beside"}, .rect = window, .role = Role::Pane, .name = "Beside"});
        drawMenuBar(frame, title_zones_.items, openBarItem(), faint);
        refreshMenu(*menu_, state_, snapshot);
        if (menu_anchor_) {
            // Under the row that the keys are on, where that one is seen.
            if (const Element* const anchor = findElement(frame.elements(), *menu_anchor_)) {
                menu_->at = {.x = anchor->rect.x + look_.sizes.pane_padding + look_.sizes.icon_size,
                             .y = anchor->rect.y + anchor->rect.height};
            }
            menu_anchor_.reset();
        }
        drawMenu(frame, below_title, title_zones_.items, *menu_);
    }
    elements_ = frame.takeElements();
    scrolls_ = frame.takeScrolls();
    focusDialogField();
    if (reveal) revealDialogFocus();

    // What is under a pointer that rests can have moved.
    if (pointer_at_ && !drag_) {
        const std::optional<ElementId> hovered = pointer_.hovered;
        pointer_.move(topElements(), *pointer_at_);
        if (hovered != pointer_.hovered) host_.requestRedraw();
    }
    drawTooltip(canvas, window);
    text_.endFrame();
}

void MainWindow::drawSplitters(Frame& frame) const {
    const Translator& t = *frame.snapshot.translator;
    parts::splitter(frame, {.kind = "splitter", .key = "tree"}, regions_.tree_splitter, t.text("gui-folders"));
    if (regions_.lower_splitter) {
        parts::splitter(frame, {.kind = "splitter", .key = "lower"}, *regions_.lower_splitter,
                        t.text(state_.panes.details ? "gui-details" : "gui-log"));
    }
    if (regions_.details_splitter) {
        parts::splitter(frame, {.kind = "splitter", .key = "details"}, *regions_.details_splitter, t.text("gui-log"));
    }
}

void MainWindow::drawTooltip(Canvas& canvas, const Rect& window) {
    if (!tooltip_ || host_.now() - tooltip_->since < kTooltipDelay) return;
    const Element* const element = tooltipAt(topElements(), tooltip_->at);
    if (element == nullptr || element->id != tooltip_->element) {
        tooltip_.reset();
        return;
    }
    const tokens::Sizes& sizes = look_.sizes;
    const float padding = sizes.space_2;
    const TextLayout& layout =
            text_.get(element->tooltip, look_.body,
                      {.kind = TextLimit::Kind::Wrap, .width = std::min(kTooltipWidth, window.width - 2 * padding)});
    Rect box{.x = tooltip_->at.x,
             .y = tooltip_->at.y + kCursorHeight,
             .width = layout.width() + 2 * padding,
             .height = layout.height() + 2 * padding};
    // Above the pointer where there is no room below it.
    if (box.y + box.height > window.y + window.height) box.y = tooltip_->at.y - box.height;
    box.x = std::max(window.x, std::min(box.x, window.x + window.width - box.width));
    box.y = std::max(window.y, box.y);
    canvas.dropShadow(box, sizes.radius_lg, look_.palette.shadow_popup);
    canvas.fillRect(box, look_.palette.popup, sizes.radius_lg);
    canvas.strokeRect(box, look_.palette.border, sizes.hairline, sizes.radius_lg);
    canvas.drawText(layout, {.x = box.x + padding, .y = box.y + padding}, look_.palette.text);
    tooltip_->drawn = true;
}

void MainWindow::restTooltip(Point at) {
    const Element* const element = drag_ || pointer_.down ? nullptr : tooltipAt(topElements(), at);
    if (element == nullptr) {
        if (tooltip_ && tooltip_->drawn) host_.requestRedraw();
        tooltip_.reset();
        return;
    }
    // A tooltip that is shown stays where it is while the pointer is on the same element.
    if (tooltip_ && tooltip_->element == element->id && tooltip_->drawn) return;
    if (tooltip_ && tooltip_->drawn) host_.requestRedraw();
    tooltip_ = Tooltip{.element = element->id, .at = at, .since = host_.now()};
}

std::optional<MenuBarItem> MainWindow::openBarItem() const {
    const auto* const item = menu_ ? std::get_if<MenuBarItem>(&menu_->kind) : nullptr;
    return item != nullptr ? std::optional(*item) : std::nullopt;
}

std::span<const Element> MainWindow::topElements() const {
    return std::span(elements_).subspan(layers_.back().elements);
}

std::span<const ScrollArea> MainWindow::topScrolls() const {
    return std::span(scrolls_).subspan(layers_.back().scrolls);
}

void MainWindow::clearTopLayer() {
    elements_.erase(elements_.begin() + static_cast<std::ptrdiff_t>(layers_.back().elements), elements_.end());
    scrolls_.erase(scrolls_.begin() + static_cast<std::ptrdiff_t>(layers_.back().scrolls), scrolls_.end());
    pointer_.cancel();
    right_pressed_.reset();
    drag_.reset();
    tooltip_.reset();
    host_.requestRedraw();
}

void MainWindow::openMenu(MenuKind kind, Point at, bool keyboard) {
    // The field is left as a click elsewhere leaves it.
    focusField(nullptr);
    settle();
    state_.edit_when_ready.reset();
    pointer_.cancel();
    right_pressed_.reset();
    drag_.reset();
    tooltip_.reset();
    menu_ = Menu{.kind = std::move(kind), .at = at};
    refreshMenu(*menu_, state_, *snapshot_);
    if (keyboard) stepPanel(menu_->panel, Key::Home);
    // Empty until it is drawn: nothing below the menu is reached meanwhile.
    layers_.push_back({.elements = elements_.size(), .scrolls = scrolls_.size()});
    host_.requestRedraw();
}

void MainWindow::openPaneMenu() {
    if (!snapshot_) return;
    if (pane_ == Pane::Tree) {
        state_.reveal_node = true;
        const ElementId node =
                state_.history ? ElementId{.kind = "history"} : ElementId{.kind = "folder", .key = state_.folder};
        const Point at{.x = regions_.tree.x, .y = regions_.tree.y};
        if (state_.history) {
            openMenu(HistoryMenu{}, at, true);
        } else {
            openMenu(FolderMenu{.folder = state_.folder}, at, true);
        }
        menu_anchor_ = node;
        return;
    }
    const std::optional<Uuid> focus = state_.selection.focus();
    const std::vector<Uuid> rows = shownIds(*snapshot_, state_);
    if (!focus || std::ranges::find(rows, *focus) == rows.end()) return;
    // As a right click does: the row is selected with it.
    onListRight({.kind = "row", .key = focus->text()}, state_, *snapshot_);
    reportFocus();
    Rect pane = regions_.list;
    if (pane_ == Pane::Details && regions_.details) pane = *regions_.details;
    if (pane_ == Pane::Log && regions_.log) pane = *regions_.log;
    const bool in_list = pane_ == Pane::List;
    state_.reveal_focus = state_.reveal_focus || in_list;
    openMenu(RowMenu{.row = *focus}, {.x = pane.x, .y = pane.y}, true);
    if (in_list) menu_anchor_ = ElementId{.kind = "row", .key = focus->text()};
}

void MainWindow::closeMenu() {
    if (!menu_) return;
    clearTopLayer();
    layers_.pop_back();
    menu_.reset();
    menu_anchor_.reset();
}

void MainWindow::finishMenu(const MenuChoice& choice) {
    // The row or the folder can have gone since the menu was drawn.
    const bool alive = menuAlive(*menu_, state_, *snapshot_);
    const MenuKind kind = menu_->kind;
    closeMenu();
    if (!alive) return;
    if (choice.move_to) {
        changeFolder(*choice.move_to, state_, *snapshot_, host_);
    } else if (choice.command) {
        if (const auto* folder = std::get_if<FolderMenu>(&kind)) {
            if (!runIn(folder->folder, *choice.command, state_, *snapshot_, host_)) {
                openDialog(*choice.command, folder->folder);
            }
        } else {
            runCommand(*choice.command);
        }
    }
    settle();
}

void MainWindow::menuKey() {
    if (!snapshot_ || !dialogs_.empty()) return;
    if (menu_) {
        closeMenu();
    } else {
        openMenu(MenuBarItem::File, {}, true);
    }
}

void MainWindow::openDialog(Command command, std::optional<std::string> folder) {
    if (!snapshot_) return;
    switch (command) {
        case Command::AddDialog: {
            const auto shown = std::ranges::find(snapshot_->folders, state_.folder, &FolderEntry::id);
            if (shown == snapshot_->folders.end()) break;
            pushDialog(std::make_unique<AddDialog>(host_, shown->id, shown->name));
            break;
        }
        case Command::Edit: {
            const std::optional<Uuid> focus = state_.selection.focus();
            const std::optional<FocusedTask>& task = snapshot_->focused;
            // The snapshot follows a change of the focus a little later.
            if (!task || task->task.id != focus) {
                state_.edit_when_ready = focus;
                break;
            }
            std::vector<Uuid> targets;
            for (const Row* row : shownRows(*snapshot_, state_)) {
                if (state_.selection.contains(row->id)) targets.push_back(row->id);
            }
            pushDialog(std::make_unique<EditDialog>(host_, std::move(targets), task->task, *snapshot_->translator));
            break;
        }
        case Command::OpenSettings:
            // The dialog opens when the core has sent the configuration.
            settings_wanted_ = true;
            host_.send(intent::OpenSettings{});
            break;
        case Command::NewFolder:
            // The settings open on the folder when the core has made it.
            folder_wanted_ = true;
            host_.send(intent::CreateFolder{});
            break;
        case Command::Shortcuts: pushDialog(std::make_unique<ShortcutsDialog>()); break;
        case Command::About: pushDialog(std::make_unique<AboutDialog>(program_)); break;
        case Command::Delete: {
            std::vector<DeleteEntry> entries;
            for (const Row* row : shownRows(*snapshot_, state_)) {
                if (!state_.selection.contains(row->id)) continue;
                entries.push_back({.id = row->id, .name = row->name, .status = row->shownStatus()});
            }
            pushDialog(std::make_unique<DeleteDialog>(std::move(entries)));
            break;
        }
        case Command::DeleteFolderTasks:
            pushDialog(std::make_unique<DeleteAllDialog>(folder.value_or(state_.folder)));
            break;
        // The others cannot run yet.
        default: break;
    }
}

void MainWindow::followList() {
    const bool open = !dialogs_.empty() && dialogs_.back().dialog->list().has_value();
    if (open == list_layer_) return;
    if (open) {
        pointer_.cancel();
        drag_.reset();
        tooltip_.reset();
        // Empty until it is drawn: nothing below the list is reached meanwhile.
        layers_.push_back({.elements = elements_.size(), .scrolls = scrolls_.size()});
    } else {
        // Its elements and its scroll area point into the list.
        clearTopLayer();
        layers_.pop_back();
    }
    list_layer_ = open;
    host_.requestRedraw();
}

void MainWindow::closeList() {
    if (dialogs_.empty()) return;
    dialogs_.back().dialog->closeList();
    followList();
}

void MainWindow::pushDialog(std::unique_ptr<Dialog> dialog) {
    closeMenu();
    closeList();
    // The field is left as a click elsewhere leaves it.
    focusField(nullptr);
    settle();
    state_.edit_when_ready.reset();
    pointer_.cancel();
    right_pressed_.reset();
    drag_.reset();
    tooltip_.reset();
    state_.drop.reset();
    dialog->setStyle(look_);
    dialogs_.push_back({.dialog = std::move(dialog)});
    // Empty until it is drawn: nothing below the dialog is reached meanwhile, and Enter confirms nothing unseen.
    layers_.push_back({.elements = elements_.size(), .scrolls = scrolls_.size()});
    host_.requestRedraw();
}

void MainWindow::closeDialogs(size_t from) {
    // With a dialog open only a field of one has the focus. It goes before the field does.
    focusField(nullptr, false);
    // Their elements point into the dialogs.
    layers_.resize(from + 2);
    clearTopLayer();
    layers_.pop_back();
    list_layer_ = false;
    for (size_t i = from; i < dialogs_.size(); ++i) {
        if (dialogs_[i].dialog.get() == settings_) settings_ = nullptr;
        if (dialogs_[i].dialog.get() == quit_) quit_ = nullptr;
    }
    dialogs_.erase(dialogs_.begin() + static_cast<std::ptrdiff_t>(from), dialogs_.end());
}

DialogContext MainWindow::dialogContext() { return {.snapshot = *snapshot_, .host = host_, .requests = requests_}; }

void MainWindow::focusDialogField() {
    if (dialogs_.empty() || !shell_.active) return;
    TextField* field = nullptr;
    if (const std::optional<ElementId>& id = dialogs_.back().focus.id) {
        const Element* const element = findElement(topElements(), *id);
        if (element != nullptr && element->enabled) field = element->field;
    }
    if (field == field_) return;
    focusField(field);
    host_.requestRedraw();
}

void MainWindow::moveDialogFocus(bool back) {
    std::vector<const Element*> stops;
    for (const Element& element : topElements()) {
        if (element.tab_stop && element.enabled) stops.push_back(&element);
    }
    if (stops.empty()) return;
    DialogFocus& focus = dialogs_.back().focus;
    size_t at = back ? stops.size() - 1 : 0;
    for (size_t i = 0; i < stops.size(); ++i) {
        if (focus.id == stops[i]->id) at = (i + (back ? stops.size() - 1 : 1)) % stops.size();
    }
    focus = {.id = stops[at]->id, .ring = true};
    enterField(stops[at]->field);
    revealDialogFocus();
    host_.requestRedraw();
}

void MainWindow::revealDialogFocus() {
    const std::optional<ElementId>& id = dialogs_.back().focus.id;
    const Element* const element = id ? findElement(topElements(), *id) : nullptr;
    if (element == nullptr || !element->scroll_area) return;
    const auto area = std::ranges::find(topScrolls(), *element->scroll_area, &ScrollArea::id);
    if (area == topScrolls().end()) return;
    Rect wanted = element->whole;
    const auto bring = [this, &wanted](const ScrollArea& into) {
        float move = 0;
        const float below = wanted.y + wanted.height - (into.view.y + into.view.height);
        const float above = wanted.y - into.view.y;
        // The top counts where the element is higher than the view.
        if (below > 0) move = std::min(below, above);
        if (above < 0) move = above;
        if (move == 0) return;
        const float before = into.state->y;
        into.state->y += move;
        clampScroll(into);
        wanted.y -= into.state->y - before;
        host_.requestRedraw();
    };
    bring(*area);
    // Also into the areas around that one, which were registered before it: a list that scrolls inside a form that
    // does.
    for (auto outer = area; outer != topScrolls().begin();) {
        --outer;
        const bool around =
                outer->view.x <= area->view.x && outer->view.x + outer->view.width >= area->view.x + area->view.width;
        if (around) bring(*outer);
    }
}

void MainWindow::clickDialog(const ElementId& id) {
    // A click beside a dialog does nothing; beside a list it closes the list.
    if (id.kind == "beside" && !list_layer_) return;
    const size_t top = dialogs_.size() - 1;
    DialogContext context = dialogContext();
    After after = After::Stay;
    if (id.kind == "dialog-close") {
        after = After::Close;
    } else if (id.kind == "button") {
        after = dialogs_[top].dialog->press(static_cast<size_t>(std::stoul(id.key)), context);
    } else {
        dialogs_[top].dialog->click(id, context);
    }
    std::unique_ptr<Dialog> asked = dialogs_[top].dialog->takeDialog();
    if (after == After::Close) closeDialogs(top);
    followList();
    if (asked) pushDialog(std::move(asked));
    host_.requestRedraw();
}

bool MainWindow::keyDownInDialog(const KeyEvent& event) {
    OpenDialog& top = dialogs_.back();
    DialogContext context = dialogContext();
    // An open list takes every key before anything else does. What it does not use is left to Windows, which gives the
    // characters that are typed into it.
    if (list_layer_) {
        const bool used = top.dialog->key(event, top.focus.id, context);
        followList();
        host_.requestRedraw();
        return used;
    }
    if (field_ != nullptr && field_->keyDown(event)) return true;
    if (top.dialog->key(event, top.focus.id, context)) {
        followList();
        host_.requestRedraw();
        return true;
    }
    // Alt+F4 and Alt+Space are for Windows. A key that nothing here uses reaches nothing below the dialog either.
    if (event.alt || event.ctrl) return false;
    if (event.key == Key::Tab) {
        moveDialogFocus(event.shift);
        return true;
    }
    if (event.shift) return false;
    if (event.key == Key::Escape) {
        if (!event.repeat) closeDialogs(dialogs_.size() - 1);
        return true;
    }
    if (event.key != Key::Enter && event.key != Key::Space) return false;

    // The control with the ring, unless it is a text field.
    if (top.focus.ring && top.focus.id) {
        const Element* const element = findElement(topElements(), *top.focus.id);
        if (element != nullptr && element->field == nullptr && element->enabled) {
            if (!event.repeat) clickDialog(ElementId(element->id));
            return true;
        }
    }
    // A field gets the character of Space.
    if (event.key == Key::Space) return false;
    const ElementId button{.kind = "button", .key = std::to_string(top.default_button)};
    const Element* const element = findElement(topElements(), button);
    if (element != nullptr && element->enabled && !event.repeat) clickDialog(button);
    return true;
}

bool MainWindow::keyDownInMenu(const KeyEvent& event) {
    // Alt+F4 and Alt+Space are for Windows.
    if (event.alt) return false;
    if (event.ctrl || event.shift) return true;
    const bool once =
            event.key == Key::Enter || event.key == Key::Space || event.key == Key::Escape || event.key == Key::F10;
    if (event.repeat && once) return true;
    const std::optional<MenuBarItem> before = openBarItem();
    if (const std::optional<MenuChoice> choice = keyInMenu(*menu_, event.key, state_, *snapshot_)) {
        finishMenu(*choice);
    } else if (openBarItem() != before) {
        clearTopLayer();
    }
    host_.requestRedraw();
    return true;
}

void MainWindow::pointerMove(Point at) {
    const bool moved = !pointer_at_ || pointer_at_->x != at.x || pointer_at_->y != at.y;
    pointer_at_ = at;
    if (drag_) {
        drag(at);
        return;
    }
    if (field_ != nullptr && pointer_.down) field_->pointerMove({.position = at, .shift = false, .click_count = 1});
    const std::optional<ElementId> hovered = pointer_.hovered;
    pointer_.move(topElements(), at);
    if (hovered != pointer_.hovered) host_.requestRedraw();
    // A pointer that rests does not take the highlight from the keys.
    if (list_layer_ && moved) {
        const Element* const element = elementAt(topElements(), at);
        if (element != nullptr && element->id.kind == "option") {
            Panel& panel = *dialogs_.back().dialog->list()->panel;
            panel.highlight = static_cast<size_t>(std::stoul(element->id.key));
            panel.keyboard = false;
            host_.requestRedraw();
        }
    }
    if (menu_ && moved) {
        if (const Element* const element = elementAt(topElements(), at)) {
            const std::optional<MenuBarItem> before = openBarItem();
            const ElementId id = element->id;
            if (pointMenu(*menu_, id, state_, *snapshot_)) host_.requestRedraw();
            if (openBarItem() != before) clearTopLayer();
        }
    }
    restTooltip(at);
}

void MainWindow::pointerLeave() {
    pointer_at_.reset();
    pointer_.leave();
    tooltip_.reset();
    host_.requestRedraw();
}

void MainWindow::pointerDown(Button button, const PointerEvent& event) {
    const Point at = event.position;
    pointer_at_ = at;
    tooltip_.reset();
    state_.edit_when_ready.reset();
    host_.requestRedraw();

    const Element* const element = elementAt(topElements(), at);
    if (menu_) {
        // Nothing but the menu gets the press: neither a pane nor a field.
        if (button == Button::Right) {
            right_pressed_.reset();
            if (element != nullptr) right_pressed_ = element->id;
            return;
        }
        pointer_.press(topElements(), at);
        if (element != nullptr && element->role == Role::ScrollBar) startDrag(*element, at);
        return;
    }
    if (!dialogs_.empty()) {
        if (button == Button::Right) {
            right_pressed_.reset();
            return;
        }
        const bool scroll_bar = element != nullptr && element->role == Role::ScrollBar;
        TextField* const pressed = element != nullptr && element->enabled ? element->field : nullptr;
        bool selected_all = false;
        // A press moves the focus to what it is on, without a ring; a scroll bar and an open list leave it.
        if (!scroll_bar && !list_layer_) {
            DialogFocus& focus = dialogs_.back().focus;
            focus = {};
            if (element != nullptr && element->enabled && (element->tab_stop || pressed != nullptr)) {
                focus.id = element->id;
            }
            selected_all = enterField(pressed);
        }
        pointer_.press(topElements(), at);
        if (pressed != nullptr && !selected_all) pressed->pointerDown(event);
        if (scroll_bar) startDrag(*element, at);
        return;
    }
    bool selected_all = false;
    if (element != nullptr && element->field != nullptr) {
        selected_all = enterField(element->field);
        if (element->field == &state_.search) pane_ = Pane::Search;
        ring_ = false;
    } else {
        focusField(nullptr);
        // A press in a pane gives it the keys, without a ring.
        const std::optional<Rect> panes[] = {regions_.tree, regions_.list, regions_.details, regions_.log};
        const Pane names[] = {Pane::Tree, Pane::List, Pane::Details, Pane::Log};
        for (size_t i = 0; i < std::size(names); ++i) {
            if (panes[i] && contains(*panes[i], at)) {
                pane_ = names[i];
                ring_ = false;
            }
        }
    }
    if (button == Button::Right) {
        right_pressed_.reset();
        if (element != nullptr) right_pressed_ = element->id;
        return;
    }
    shift_ = event.shift;
    ctrl_ = event.ctrl;

    pointer_.press(topElements(), at);
    if (element == nullptr) return;
    if (element->field != nullptr && !selected_all) element->field->pointerDown(event);
    if (element->role == Role::Splitter || element->role == Role::ScrollBar) startDrag(*element, at);
}

void MainWindow::startDrag(const Element& element, Point at) {
    if (element.role == Role::ScrollBar) {
        const std::optional<ScrollBarOf> of = scrollOfBar(topScrolls(), element.id);
        if (!of) return;
        const std::optional<ScrollBar> bar = scrollBar(*of->area, of->axis, look_.sizes.scrollbar_width);
        if (!bar) return;
        if (contains(bar->thumb, at)) {
            const bool across = of->axis == ScrollAxis::X;
            drag_ = Drag{.id = element.id, .grip = across ? at.x - bar->thumb.x : at.y - bar->thumb.y};
        } else {
            pageScroll(*of->area, of->axis, at, look_.sizes.scrollbar_width);
        }
        return;
    }
    if (element.id.kind == "column") {
        const auto column = static_cast<size_t>(element.id.key.front() - '0');
        drag_ = Drag{.id = element.id, .grip = at.x, .width = state_.column_widths[column]};
        return;
    }
    // Where the line was taken, so that it does not jump to the pointer.
    float grip = 0;
    if (element.id.key == "tree") {
        grip = at.x - regions_.tree_splitter.x;
    } else if (element.id.key == "lower" && regions_.lower_splitter) {
        grip = at.y - regions_.lower_splitter->y;
    } else if (element.id.key == "details" && regions_.details_splitter) {
        grip = at.x - regions_.details_splitter->x;
    }
    drag_ = Drag{.id = element.id, .grip = grip};
}

void MainWindow::drag(Point at) {
    host_.requestRedraw();
    if (const std::optional<ScrollBarOf> of = scrollOfBar(topScrolls(), drag_->id)) {
        const float start = (of->axis == ScrollAxis::X ? at.x : at.y) - drag_->grip;
        dragThumb(*of->area, of->axis, start, look_.sizes.scrollbar_width);
    } else if (drag_->id.kind == "column") {
        const auto column = static_cast<size_t>(drag_->id.key.front() - '0');
        dragColumn(state_, column, drag_->width + at.x - drag_->grip);
    } else if (drag_->id.key == "tree") {
        state_.panes.tree_width = at.x - drag_->grip - regions_.tree.x;
    } else if (drag_->id.key == "lower" && regions_.lower) {
        const float edge = at.y - drag_->grip;
        state_.panes.lower_height = regions_.lower->y + regions_.lower->height - edge - look_.sizes.hairline;
    } else if (drag_->id.key == "details" && regions_.lower) {
        const float edge = at.x - drag_->grip;
        state_.panes.details_share = (edge - regions_.lower->x) / (regions_.lower->width - look_.sizes.hairline);
    }
}

void MainWindow::pointerUp(Button button, Point at) {
    host_.requestRedraw();
    if (button == Button::Right) {
        const Element* const element = elementAt(topElements(), at);
        const bool clicked = snapshot_ && element != nullptr && right_pressed_ == element->id;
        right_pressed_.reset();
        if (!clicked) return;
        const ElementId id = element->id;
        if (menu_) {
            if (id.kind == "beside" || id.kind == "menu-bar") closeMenu();
            return;
        }
        onListRight(id, state_, *snapshot_);
        reportFocus();
        if (id.kind == "row") {
            if (const std::optional<Uuid> row = Uuid::parse(id.key)) openMenu(RowMenu{.row = *row}, at, false);
        } else if (id.kind == "folder") {
            openMenu(FolderMenu{.folder = id.key}, at, false);
        } else if (id.kind == "history") {
            openMenu(HistoryMenu{}, at, false);
        }
        return;
    }
    drag_.reset();
    if (field_ != nullptr) field_->pointerUp();
    const std::optional<ElementId> clicked = pointer_.release(topElements(), at);
    if (!clicked || !snapshot_) return;

    if (menu_) {
        const std::optional<MenuBarItem> before = openBarItem();
        if (const std::optional<MenuChoice> choice = clickMenu(*menu_, *clicked, state_, *snapshot_)) {
            finishMenu(*choice);
        } else if (openBarItem() != before) {
            clearTopLayer();
        }
        return;
    }
    if (!dialogs_.empty()) {
        clickDialog(*clicked);
        return;
    }
    if (clicked->kind == "menu-bar") {
        openMenu(static_cast<MenuBarItem>(clicked->key.front() - '0'), {}, false);
        return;
    }
    if (const std::optional<Command> command = toolbarCommand(*clicked)) {
        runCommand(*command);
        return;
    }
    onTree(*clicked, state_, *snapshot_, host_);
    onList(*clicked, state_, *snapshot_, shift_, ctrl_);
    onStatus(*clicked, state_, *snapshot_, host_);
    onDetails(*clicked, state_);
    onLog(*clicked, state_);
    settle();
}

void MainWindow::runCommand(Command command) {
    const Snapshot nothing;
    if (!run(command, state_, snapshot_ ? *snapshot_ : nothing, host_)) {
        if (command == Command::Quit) {
            close(CloseSource::QuitCommand);
        } else {
            openDialog(command);
        }
    }
    settle();
    host_.requestRedraw();
}

void MainWindow::settle() {
    // The search field is only shown in History, and a pane can have been closed.
    if (!state_.history && field_ == &state_.search) focusField(nullptr);
    if ((pane_ == Pane::Search && field_ != &state_.search) || (pane_ == Pane::Details && !state_.panes.details) ||
        (pane_ == Pane::Log && !state_.panes.log)) {
        pane_ = Pane::List;
    }
    reportFocus();
}

void MainWindow::captureLost() {
    pointer_.cancel();
    right_pressed_.reset();
    drag_.reset();
    tooltip_.reset();
    if (field_ != nullptr) field_->pointerUp();
    host_.requestRedraw();
}

void MainWindow::wheel(const WheelEvent& event) {
    tooltip_.reset();
    scrollByWheel(topScrolls(), event.position, event.x, event.y, event.rows);
    host_.requestRedraw();
}

bool MainWindow::keyDown(const KeyEvent& event) {
    if (tooltip_) host_.requestRedraw();
    tooltip_.reset();
    // A key that is held down is not another one.
    if (!event.repeat) state_.edit_when_ready.reset();
    // The keys of a menu come before those of a field.
    if (menu_) return keyDownInMenu(event);
    if (!dialogs_.empty()) return keyDownInDialog(event);
    if (event.key == Key::F10 && !event.shift && !event.ctrl && !event.alt) {
        if (!event.repeat) menuKey();
        return true;
    }
    if (field_ != nullptr) {
        if (field_->keyDown(event)) return true;
        if (event.key != Key::Tab && event.key != Key::Enter && event.key != Key::Escape) return false;
    }
    if (event.key == Key::Tab) {
        if (event.ctrl || event.alt) return false;
        moveFocus(event.shift);
        return true;
    }
    // Enter or Escape in a field.
    if (field_ != nullptr) {
        if (event.ctrl || event.alt) return false;
        if (field_ == &state_.limit_box && event.key == Key::Escape && snapshot_) restoreLimit(state_, *snapshot_);
        focusField(nullptr);
        settle();
        return true;
    }
    const bool menu_key = event.key == Key::Menu && !event.shift;
    if ((menu_key || (event.key == Key::F10 && event.shift)) && !event.ctrl && !event.alt) {
        if (!event.repeat) openPaneMenu();
        return true;
    }
    if (const std::optional<Command> command = commandFor(event)) {
        // A key that is held down repeats a movement and not a command.
        if (!event.repeat) runCommand(*command);
        return true;
    }
    return moveInPane(event);
}

bool MainWindow::moveInPane(const KeyEvent& event) {
    if (event.ctrl || event.alt) return false;
    if (pane_ == Pane::Details || pane_ == Pane::Log) return scrollPane(event.key);
    const std::optional<Step> step = stepFor(event, state_.page_rows);
    if (!step || !snapshot_) return false;
    if (pane_ == Pane::Tree) {
        stepTree(*step, state_, *snapshot_, host_);
    } else if (pane_ == Pane::List) {
        state_.selection.step(shownIds(*snapshot_, state_), *step, event.shift);
        state_.reveal_focus = true;
        state_.notice.reset();
    } else {
        return false;
    }
    settle();
    host_.requestRedraw();
    return true;
}

bool MainWindow::scrollPane(Key key) {
    if (pane_ != Pane::Details && pane_ != Pane::Log) return false;
    const std::string_view kind = pane_ == Pane::Details ? "details" : "log";
    const auto area = std::ranges::find_if(scrolls_, [kind](const ScrollArea& one) { return one.id.kind == kind; });
    // Without a download there is nothing to scroll.
    if (area == scrolls_.end()) return false;
    float& y = area->state->y;
    switch (key) {
        case Key::Up: y -= area->row; break;
        case Key::Down: y += area->row; break;
        case Key::PageUp: y -= area->view.height; break;
        case Key::PageDown: y += area->view.height; break;
        case Key::Home: y = 0; break;
        case Key::End: y = area->content_height; break;
        default: return false;
    }
    clampScroll(*area);
    host_.requestRedraw();
    return true;
}

void MainWindow::moveFocus(bool back) {
    std::vector<Pane> panes{Pane::Tree};
    if (state_.history) panes.push_back(Pane::Search);
    panes.push_back(Pane::List);
    if (state_.panes.details) panes.push_back(Pane::Details);
    if (state_.panes.log) panes.push_back(Pane::Log);
    const auto found = std::ranges::find(panes, pane_);
    const size_t at = found == panes.end() ? 0 : static_cast<size_t>(found - panes.begin());
    pane_ = panes[(at + (back ? panes.size() - 1 : 1)) % panes.size()];
    ring_ = true;
    focusField(pane_ == Pane::Search ? &state_.search : nullptr);
    host_.requestRedraw();
}

void MainWindow::focusField(TextField* field, bool commits) {
    if (field == field_) return;
    TextField* const before = field_;
    if (field_ != nullptr) {
        host_.finishComposition(CompositionEnd::Complete);
        field_->setFocused(false);
    }
    field_ = field;
    if (field_ != nullptr) field_->setFocused(true);
    if (before != &state_.limit_box || !snapshot_) return;
    if (commits) {
        commitLimit(state_, *snapshot_, host_);
    } else {
        restoreLimit(state_, *snapshot_);
    }
}

bool MainWindow::enterField(TextField* field) {
    const bool selects = field != nullptr && field != field_ && field->selectsOnEntry();
    focusField(field);
    if (selects) field->select(0, field->text().size());
    return selects;
}

CursorKind MainWindow::cursorAt(Point at) const {
    const Element* const element = drag_ ? findElement(elements_, drag_->id) : elementAt(topElements(), at);
    return element == nullptr ? CursorKind::Arrow : element->cursor;
}

void MainWindow::typed(std::string_view text) {
    if (dialogs_.empty()) return;
    DialogContext context = dialogContext();
    dialogs_.back().dialog->typed(text, context);
    host_.requestRedraw();
}

void MainWindow::setShellState(const ShellState& state) {
    if (state == shell_) return;
    shell_ = state;
    if (!shell_.active) {
        closeMenu();
        closeList();
        // The user did not leave the box, so a number that is half typed must not become the limit.
        focusField(nullptr, false);
        tooltip_.reset();
    }
    // At once, so that what was copied in another program can be pasted into a dialog.
    focusDialogField();
    host_.requestRedraw();
}

std::optional<std::chrono::milliseconds> MainWindow::untilNextFrame() const {
    std::optional<std::chrono::milliseconds> next;
    if (tooltip_ && !tooltip_->drawn) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(tooltip_->since + kTooltipDelay - host_.now());
        next = std::max(left, std::chrono::milliseconds(0));
    }
    if (field_ != nullptr) {
        if (const auto blink = field_->untilBlink()) next = next ? std::min(*next, *blink) : *blink;
    }
    return next;
}

// Nothing is dropped while a dialog is open, nor before there is a folder to add to.
bool MainWindow::acceptsDrop() const { return dialogs_.empty() && !state_.folder.empty(); }

void MainWindow::dragOver(Point at) {
    closeMenu();
    if (!acceptsDrop()) return;
    const Element* const element = elementAt(topElements(), at);
    const bool on_row = element != nullptr && element->id.kind == "folder";
    const DropTarget target{.folder = on_row ? element->id.key : state_.folder, .on_row = on_row};
    if (state_.drop == target) return;
    state_.drop = target;
    host_.requestRedraw();
}

void MainWindow::dragLeave() {
    if (!state_.drop) return;
    state_.drop.reset();
    host_.requestRedraw();
}

void MainWindow::drop(Point at, DroppedData data) {
    if (!acceptsDrop()) return;
    dragOver(at);
    // The folder of the row that it was dropped on, which is not selected by that, else the one that is shown.
    std::string folder = state_.drop->folder;
    state_.drop.reset();
    state_.notice.reset();
    host_.send(intent::Register{.input = std::move(data), .folder = std::move(folder)});
    host_.requestRedraw();
}

}  // namespace dwso
