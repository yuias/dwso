#include "tui/tui_screen.h"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "contract/intent.h"
#include "front/delete_form.h"
#include "tui/dialogs/add.h"
#include "tui/dialogs/delete.h"
#include "tui/dialogs/edit.h"
#include "tui/view/list.h"
#include "tui/view/status.h"
#include "tui/view/tree.h"

namespace dwso {
namespace {

constexpr int kTreeWidth = 22;
// Narrower than this, the tree is shown only while it has the keys.
constexpr int kNarrow = 60;
// Narrower than this, the details that are to be beside the list are below it.
constexpr int kWide = 100;
// Lines that one step of the wheel moves by.
constexpr int kWheelLines = 3;
// A place behind the last line of any text, which the next frame brings back to the end.
constexpr int kToEnd = 1 << 24;

// Gives the paste of the front ends the text that the terminal sent, in the place of the clipboard.
class PastedText : public CommandHost {
public:
    PastedText(CommandHost& host, const input::Paste& paste) : host_(host), paste_(paste) {}

    void send(Intent intent) override { host_.send(std::move(intent)); }
    std::expected<UrlInput, ClipboardError> readUrls() override {
        if (paste_.too_large) return std::unexpected(ClipboardError::TooLarge);
        return PastedData{.text = paste_.text};
    }
    bool writeClipboard(std::string_view text) override { return host_.writeClipboard(text); }

private:
    CommandHost& host_;
    const input::Paste& paste_;
};

}  // namespace

TuiScreen::TuiScreen(CommandHost& host, ProgramInfo program, std::function<void(std::string_view)> warn)
    : host_(host),
      program_(std::move(program)),
      warn_(std::move(warn)),
      // The defaults, so that quit works before the first snapshot.
      bindings_(KeyBindings::build({}).bindings) {}

void TuiScreen::onEvent(const UiEvent& event) {
    if (const auto* changed = std::get_if<ui_event::SnapshotChanged>(&event)) {
        takeSnapshot(changed->snapshot);
    } else if (const auto* noticed = std::get_if<ui_event::Noticed>(&event)) {
        view_.notice = noticed->notice;
    } else if (std::holds_alternative<ui_event::Previewed>(event)) {
        if (tui::Dialog* const open_dialog = dialog()) open_dialog->onEvent(event);
    } else if (std::holds_alternative<ui_event::Quit>(event)) {
        ended_ = true;
    }
}

void TuiScreen::takeSnapshot(std::shared_ptr<const Snapshot> snapshot) {
    snapshot_ = std::move(snapshot);
    if (snapshot_->keybindings != table_) {
        table_ = snapshot_->keybindings;
        KeyBindings::Built built = KeyBindings::build(table_);
        bindings_ = std::move(built.bindings);
        for (const std::string& warning : built.warnings) warn_(warning);
    }
    if (const std::optional<std::string> next = followFolders(view_, *snapshot_)) {
        host_.send(intent::SelectFolder{.folder = *next});
        tree_.reveal = true;
        if (!view_.history) list_.reveal = true;
    }
    followList();
    // A menu, a picker or a dialog goes with what it was opened for.
    if (const auto* menu = std::get_if<tui::Menu>(&layer_); menu != nullptr && !menuAlive(*menu, view_, *snapshot_)) {
        open({});
    } else if (const auto* picker = std::get_if<tui::Picker>(&layer_);
               picker != nullptr && picker->moved && picker->moved->targets(shownIds(*snapshot_, view_)).empty()) {
        open({});
    } else if (tui::Dialog* const open_dialog = dialog();
               open_dialog != nullptr && open_dialog->onSnapshot(*snapshot_) == tui::After::Close) {
        open({});
    }
    // Edit was asked for before the snapshot had the values of its row.
    if (view_.edit_when_ready) {
        if (view_.edit_when_ready != view_.selection.focus()) {
            view_.edit_when_ready.reset();
        } else if (snapshot_->focused && snapshot_->focused->task.id == *view_.edit_when_ready) {
            view_.edit_when_ready.reset();
            // Not through command(), which would take away a notice that came meanwhile.
            QueueView view = view_;
            view.selection = view_.selection.orFocus();
            if (std::holds_alternative<std::monostate>(layer_) && canRun(Command::Edit, view, *snapshot_)) {
                openDialog(Command::Edit, view.selection);
            }
        }
    }
    // A cursor that was seen stays seen when rows come and go above it.
    list_.reveal = list_.reveal || list_.cursor_seen;
    tree_.reveal = tree_.reveal || tree_.cursor_seen;
}

void TuiScreen::followList() {
    const std::vector<Uuid> rows = shownIds(*snapshot_, view_);
    view_.selection.reconcile(rows);
    if (!view_.selection.focus()) view_.selection.moveFocus(rows, {.kind = Step::Kind::First});
    reportFocus();
}

void TuiScreen::reportFocus() {
    if (const auto focus = view_.selection.takeFocusChange()) host_.send(intent::Focus{.id = *focus});
}

void TuiScreen::onInput(const InputEvent& event) {
    if (const auto* key = std::get_if<KeyPress>(&event)) {
        view_.edit_when_ready.reset();
        onKey(*key);
        return;
    }
    if (!snapshot_) return;
    if (const auto* pasted = std::get_if<input::Paste>(&event)) {
        paste(*pasted);
    } else {
        onMouse(std::get<input::Mouse>(event));
    }
}

void TuiScreen::onKey(const KeyPress& key) {
    if (std::holds_alternative<Search>(layer_)) {
        searchKey(key);
    } else if (std::holds_alternative<tui::Menu>(layer_)) {
        menuKey(key);
    } else if (std::holds_alternative<tui::Picker>(layer_)) {
        pickerKey(key);
    } else if (std::holds_alternative<tui::Help>(layer_)) {
        helpKey(key);
    } else if (dialog() != nullptr) {
        dialogKey(key);
    } else if (const std::optional<KeyAction> action = bindings_.resolve(KeyContext::Normal, key)) {
        act(*action);
    }
}

void TuiScreen::command(Command command) { this->command(command, view_.selection.orFocus()); }

void TuiScreen::command(Command command, const Selection& acting) {
    QueueView view = view_;
    view.selection = acting;
    // False for a command that the screen carries out itself.
    const bool ran = run(command, view, *snapshot_, host_);
    view_.notice = view.notice;
    if (!ran) openDialog(command, acting);
}

void TuiScreen::openDialog(Command command, const Selection& acting) {
    if (command == Command::AddDialog) {
        const auto folder = std::ranges::find(snapshot_->folders, view_.folder, &FolderEntry::id);
        if (folder != snapshot_->folders.end()) open(std::make_unique<tui::AddDialog>(folder->id, folder->name));
    } else if (command == Command::Edit) {
        // The snapshot follows a change of the focus a little later.
        if (!snapshot_->focused || snapshot_->focused->task.id != acting.focus()) {
            view_.edit_when_ready = acting.focus();
            return;
        }
        open(std::make_unique<tui::EditDialog>(acting.targets(shownIds(*snapshot_, view_)), snapshot_->focused->task));
    } else if (command == Command::Delete) {
        QueueView view = view_;
        view.selection = acting;
        open(std::make_unique<tui::DeleteDialog>(deleteEntries(view, *snapshot_)));
    }
}

tui::Dialog* TuiScreen::dialog() {
    const auto* const held = std::get_if<std::unique_ptr<tui::Dialog>>(&layer_);
    return held != nullptr ? held->get() : nullptr;
}

void TuiScreen::dialogKey(const KeyPress& key) {
    if (isPasteKey(key)) {
        insertIntoDialog(host_);
        return;
    }
    tui::DialogContext context{.snapshot = *snapshot_, .host = host_, .requests = requests_};
    if (dialog()->onKey(key, bindings_, context) == tui::After::Close) open({});
}

void TuiScreen::pressButton(size_t button) {
    tui::DialogContext context{.snapshot = *snapshot_, .host = host_, .requests = requests_};
    if (dialog()->press(button, context) == tui::After::Close) {
        open({});
    } else {
        // The buttons of the frame drawn last can be others by now.
        hits_.clear();
    }
}

void TuiScreen::insertIntoDialog(CommandHost& from) {
    tui::Dialog* const open_dialog = dialog();
    LineEdit* const line = open_dialog->focusedField();
    if (line == nullptr) return;
    const std::string before = line->text();
    insertInto(*line, from);
    if (line->text() != before) open_dialog->edited();
}

void TuiScreen::act(KeyAction action) {
    if (action == KeyAction::Quit) {
        ended_ = true;
        return;
    }
    if (!snapshot_) return;
    switch (action) {
        case KeyAction::MoveUp: move({.kind = Step::Kind::Rows, .rows = -1}); break;
        case KeyAction::MoveDown: move({.kind = Step::Kind::Rows, .rows = 1}); break;
        case KeyAction::MoveToTop: move({.kind = Step::Kind::First}); break;
        case KeyAction::MoveToBottom: move({.kind = Step::Kind::Last}); break;
        case KeyAction::PageUp: movePage(-1); break;
        case KeyAction::PageDown: movePage(1); break;
        case KeyAction::FocusNextPane: focusPane(1); break;
        case KeyAction::FocusPrevPane: focusPane(-1); break;
        case KeyAction::FocusLeft: pane_ = Pane::Tree; break;
        case KeyAction::FocusRight:
            if (pane_ == Pane::Tree) {
                pane_ = Pane::List;
            } else if (details_ != Details::Hidden) {
                pane_ = Pane::Details;
            }
            break;
        case KeyAction::SelectItem:
            // The folder under the cursor of the tree is shown already.
            if (pane_ == Pane::Tree) {
                pane_ = Pane::List;
            } else {
                toggleDetails();
            }
            break;
        case KeyAction::ToggleSelection:
            if (const std::optional<Uuid> focus = view_.selection.focus(); focus && pane_ != Pane::Tree) {
                view_.selection.toggle(shownIds(*snapshot_, view_), *focus);
            }
            break;
        case KeyAction::SelectAll:
            if (pane_ != Pane::Tree) run(Command::SelectAll, view_, *snapshot_, host_);
            break;
        case KeyAction::DeselectAll:
            run(Command::ClearSelection, view_, *snapshot_, host_);
            if (view_.history) {
                view_.search.clear();
                followList();
            }
            break;
        case KeyAction::ToggleDownload: command(pane_ == Pane::Tree ? Command::StartFolder : Command::Toggle); break;
        case KeyAction::RetryDownload: command(Command::Retry); break;
        case KeyAction::ResumeAll: command(Command::ResumeAll); break;
        case KeyAction::PauseAll: command(Command::PauseAll); break;
        case KeyAction::Undo: command(Command::Undo); break;
        case KeyAction::ToggleDetails: toggleDetails(); break;
        case KeyAction::CycleDetailsPosition: cycleDetails(); break;
        case KeyAction::ReloadConfig:
            view_.notice.reset();
            host_.send(intent::ReloadConfig{});
            break;
        case KeyAction::OpenContextMenu: openMenu(std::nullopt); break;
        case KeyAction::OpenSearch:
            if (view_.history) startSearch();
            break;
        case KeyAction::OpenHelp: open(tui::Help{}); break;
        case KeyAction::SwitchFolder: openPicker(std::nullopt); break;
        case KeyAction::AddDownload: command(Command::AddDialog); break;
        case KeyAction::DeleteDownload:
            if (pane_ != Pane::Tree) command(Command::Delete);
            break;
        case KeyAction::EditItem: command(Command::Edit); break;
        // There is no screen for the settings.
        case KeyAction::OpenSettings:
        // Not bound on the main screen, or handled above.
        case KeyAction::Back:
        case KeyAction::ConfirmYes:
        case KeyAction::ConfirmNo:
        case KeyAction::Quit: break;
    }
}

void TuiScreen::open(Layer layer) {
    layer_ = std::move(layer);
    hits_.clear();
}

void TuiScreen::openMenu(std::optional<tui::Anchor> at) {
    tui::Menu menu{.at = at};
    if (pane_ != Pane::Tree) {
        const std::optional<Uuid> focus = view_.selection.focus();
        if (!focus) return;
        menu.target = tui::RowTarget{.row = *focus, .acting = view_.selection.orFocus()};
        list_.reveal = true;
    } else {
        if (view_.history) {
            menu.target = tui::HistoryTarget{};
        } else {
            menu.target = tui::FolderTarget{.folder = view_.folder};
        }
        tree_.reveal = true;
    }
    stepMenu(menu, menuEntries(menu, view_, *snapshot_, bindings_), 1);
    open(std::move(menu));
}

void TuiScreen::menuKey(const KeyPress& key) {
    auto& menu = std::get<tui::Menu>(layer_);
    const std::vector<tui::MenuEntry> entries = menuEntries(menu, view_, *snapshot_, bindings_);
    if (const std::optional<KeyAction> action = bindings_.resolve(KeyContext::Menu, key)) {
        if (*action == KeyAction::MoveUp || *action == KeyAction::MoveDown) {
            stepMenu(menu, entries, *action == KeyAction::MoveUp ? -1 : 1);
        } else if (*action == KeyAction::Back) {
            open({});
        } else if (const std::optional<size_t> index =
                           *action == KeyAction::SelectItem ? menu.highlight : entryOf(entries, *action)) {
            chooseEntry(*index);
        }
        return;
    }
    if (key.code != KeyCode::Character || key.ctrl || key.alt) return;
    const auto entry = std::ranges::find(entries, key.character, &tui::MenuEntry::letter);
    if (entry != entries.end()) chooseEntry(static_cast<size_t>(entry - entries.begin()));
}

void TuiScreen::chooseEntry(size_t index) {
    const tui::Menu menu = std::get<tui::Menu>(layer_);
    const std::vector<tui::MenuEntry> entries = menuEntries(menu, view_, *snapshot_, bindings_);
    if (index >= entries.size() || !entries[index].enabled) return;
    open({});
    const std::optional<Command> chosen = entries[index].command;
    if (const auto* row = std::get_if<tui::RowTarget>(&menu.target)) {
        if (chosen) {
            command(*chosen, row->acting);
        } else {
            openPicker(row->acting);
        }
    } else if (const auto* folder = std::get_if<tui::FolderTarget>(&menu.target)) {
        // False for Delete all, which asks first.
        if (!runIn(folder->folder, *chosen, view_, *snapshot_, host_)) {
            open(std::make_unique<tui::DeleteAllDialog>(folder->folder));
        }
    } else {
        run(*chosen, view_, *snapshot_, host_);
    }
}

void TuiScreen::openPicker(std::optional<Selection> moved) {
    tui::Picker picker{.moved = std::move(moved), .highlight = view_.folder};
    picker.scroll.reveal = true;
    open(std::move(picker));
}

void TuiScreen::pickerKey(const KeyPress& key) {
    auto& picker = std::get<tui::Picker>(layer_);
    const std::optional<KeyAction> action = bindings_.resolve(KeyContext::Dialog, key);
    if (!action) return;
    const auto rows = [](ptrdiff_t count) { return Step{.kind = Step::Kind::Rows, .rows = count}; };
    const ptrdiff_t page = std::max(1, picker.scroll.seen - 1);
    switch (*action) {
        case KeyAction::MoveUp: stepPicker(picker, *snapshot_, rows(-1)); break;
        case KeyAction::MoveDown: stepPicker(picker, *snapshot_, rows(1)); break;
        case KeyAction::PageUp: stepPicker(picker, *snapshot_, rows(-page)); break;
        case KeyAction::PageDown: stepPicker(picker, *snapshot_, rows(page)); break;
        case KeyAction::MoveToTop: stepPicker(picker, *snapshot_, {.kind = Step::Kind::First}); break;
        case KeyAction::MoveToBottom: stepPicker(picker, *snapshot_, {.kind = Step::Kind::Last}); break;
        // A copy, because picking closes the picker.
        case KeyAction::SelectItem: pick(std::string(picker.highlight)); break;
        case KeyAction::Back: open({}); break;
        default: break;
    }
}

void TuiScreen::pick(const std::string& folder) {
    const auto found = std::ranges::find(snapshot_->folders, folder, &FolderEntry::id);
    // A folder that is gone does nothing.
    if (found == snapshot_->folders.end()) return;
    const std::optional<Selection> moved = std::get<tui::Picker>(layer_).moved;
    open({});
    if (moved) {
        QueueView view = view_;
        view.selection = *moved;
        changeFolder(folder, view, *snapshot_, host_);
        view_.notice = view.notice;
    } else {
        showNode(static_cast<size_t>(found - snapshot_->folders.begin()));
        tree_.reveal = true;
    }
}

void TuiScreen::helpKey(const KeyPress& key) {
    auto& help = std::get<tui::Help>(layer_);
    const std::optional<KeyAction> action = bindings_.resolve(KeyContext::Help, key);
    if (!action) return;
    const int page = std::max(1, help.seen - 1);
    // The next frame keeps the place within the lines.
    switch (*action) {
        case KeyAction::MoveUp: help.top -= 1; break;
        case KeyAction::MoveDown: help.top += 1; break;
        case KeyAction::PageUp: help.top -= page; break;
        case KeyAction::PageDown: help.top += page; break;
        case KeyAction::MoveToTop: help.top = 0; break;
        case KeyAction::MoveToBottom: help.top = kToEnd; break;
        case KeyAction::Back:
        case KeyAction::OpenHelp: open({}); break;
        default: break;
    }
}

void TuiScreen::startSearch() {
    pane_ = Pane::List;
    layer_ = Search{.line = LineEdit(view_.search)};
}

void TuiScreen::searchKey(const KeyPress& key) {
    const bool plain = !key.ctrl && !key.alt;
    if (plain && key.code == KeyCode::Enter) {
        layer_ = {};
        return;
    }
    if (plain && key.code == KeyCode::Escape) {
        std::get<Search>(layer_).line = LineEdit();
        applySearch();
        layer_ = {};
        return;
    }
    LineEdit& line = std::get<Search>(layer_).line;
    if (isPasteKey(key)) {
        insertInto(line, host_);
    } else {
        line.onKey(key);
    }
    applySearch();
}

void TuiScreen::applySearch() {
    const std::string& text = std::get<Search>(layer_).line.text();
    if (view_.search == text) return;
    view_.search = text;
    list_.reveal = true;
    followList();
}

void TuiScreen::insertInto(LineEdit& line, CommandHost& from) {
    const std::expected<UrlInput, ClipboardError> input = from.readUrls();
    if (!input) {
        view_.notice = clipboardNotice(input.error());
    } else if (const auto* pasted = std::get_if<PastedData>(&*input)) {
        line.insert(pasted->text);
    }
}

size_t TuiScreen::currentNode() const {
    if (view_.history) return snapshot_->folders.size();
    const auto found = std::ranges::find(snapshot_->folders, view_.folder, &FolderEntry::id);
    return static_cast<size_t>(found - snapshot_->folders.begin());
}

void TuiScreen::showNode(size_t node) {
    if (node == currentNode()) return;
    if (node == snapshot_->folders.size()) {
        view_.showHistory();
    } else {
        const std::string& folder = snapshot_->folders[node].id;
        view_.showFolder(folder);
        host_.send(intent::SelectFolder{.folder = folder});
    }
    list_.top = 0;
    list_.reveal = true;
    followList();
}

void TuiScreen::move(Step step) {
    if (pane_ == Pane::Tree) {
        // History is behind the folders.
        const auto last = static_cast<ptrdiff_t>(snapshot_->folders.size());
        ptrdiff_t to = 0;
        if (step.kind == Step::Kind::Last) to = last;
        if (step.kind == Step::Kind::Rows) {
            to = std::clamp<ptrdiff_t>(static_cast<ptrdiff_t>(currentNode()) + step.rows, 0, last);
        }
        showNode(static_cast<size_t>(to));
        tree_.reveal = true;
    } else if (pane_ == Pane::List) {
        view_.selection.moveFocus(shownIds(*snapshot_, view_), step);
        list_.reveal = true;
        reportFocus();
    } else if (step.kind == Step::Kind::First) {
        details_scroll_ = {.task = details_scroll_.task};
    } else if (step.kind == Step::Kind::Last) {
        details_scroll_.to_end = true;
        details_scroll_.move = 0;
    } else {
        details_scroll_.move += static_cast<int>(step.rows);
    }
}

void TuiScreen::movePage(int direction) {
    int seen = details_seen_;
    if (pane_ == Pane::Tree) seen = tree_.seen;
    if (pane_ == Pane::List) seen = list_.seen;
    // One row stays, so that the eye finds its place.
    move({.kind = Step::Kind::Rows, .rows = direction * std::max(1, seen - 1)});
}

void TuiScreen::focusPane(int direction) {
    const int panes = details_ == Details::Hidden ? 2 : 3;
    pane_ = static_cast<Pane>((static_cast<int>(pane_) + direction + panes) % panes);
}

void TuiScreen::toggleDetails() {
    if (details_ == Details::Hidden) {
        details_ = shown_details_;
        return;
    }
    shown_details_ = std::exchange(details_, Details::Hidden);
    if (pane_ == Pane::Details) pane_ = Pane::List;
}

void TuiScreen::cycleDetails() {
    if (details_ == Details::Below) {
        details_ = Details::Beside;
    } else if (details_ == Details::Beside) {
        toggleDetails();
    } else {
        details_ = Details::Below;
    }
}

void TuiScreen::paste(const input::Paste& paste) {
    PastedText pasted(host_, paste);
    if (std::holds_alternative<std::monostate>(layer_)) {
        run(Command::Paste, view_, *snapshot_, pasted);
    } else if (auto* search = std::get_if<Search>(&layer_)) {
        insertInto(search->line, pasted);
        applySearch();
    } else if (dialog() != nullptr) {
        insertIntoDialog(pasted);
    }
}

void TuiScreen::onMouse(const input::Mouse& mouse) {
    // From the top down.
    const auto under = [&](const auto& matches) -> const Hit* {
        for (const Hit& hit : std::views::reverse(hits_)) {
            if (hit.box.Contain(mouse.x, mouse.y) && matches(hit)) return &hit;
        }
        return nullptr;
    };

    if (mouse.kind == input::Mouse::Kind::WheelUp || mouse.kind == input::Mouse::Kind::WheelDown) {
        const int lines = mouse.kind == input::Mouse::Kind::WheelUp ? -kWheelLines : kWheelLines;
        // A card has the wheel to itself.
        if (auto* picker = std::get_if<tui::Picker>(&layer_)) {
            picker->scroll.top += lines;
            return;
        }
        if (auto* help = std::get_if<tui::Help>(&layer_)) {
            help->top += lines;
            return;
        }
        if (tui::Dialog* const open_dialog = dialog()) {
            open_dialog->scroll(lines);
            return;
        }
        if (std::holds_alternative<tui::Menu>(layer_)) return;
        const Hit* const hit = under([](const Hit& h) { return std::holds_alternative<hit::OfPane>(h.what); });
        if (hit == nullptr) return;
        const Pane pane = std::get<hit::OfPane>(hit->what).pane;
        // The tree and the list move what is seen, not the cursor. The next frame keeps the place within the rows.
        if (pane == Pane::Tree) {
            tree_.top += lines;
        } else if (pane == Pane::List) {
            list_.top += lines;
        } else {
            details_scroll_.move += lines;
        }
        return;
    }

    // A press ends the wait for the values of Edit.
    view_.edit_when_ready.reset();
    const Hit* const hit = under([](const Hit&) { return true; });
    if (hit == nullptr) return;
    const bool left = mouse.kind == input::Mouse::Kind::Left;
    const Target what = hit->what;
    const bool beside = std::holds_alternative<hit::Beside>(what);
    if (std::holds_alternative<tui::Menu>(layer_)) {
        if (const auto* entry = std::get_if<hit::OfEntry>(&what)) {
            if (left) chooseEntry(entry->index);
        } else if (beside) {
            open({});
        }
        return;
    }
    if (std::holds_alternative<tui::Picker>(layer_)) {
        if (const auto* choice = std::get_if<hit::OfChoice>(&what)) {
            if (left) pick(choice->id);
        } else if (beside) {
            open({});
        }
        return;
    }
    if (std::holds_alternative<tui::Help>(layer_)) {
        if (beside) open({});
        return;
    }
    // A press beside a dialog does nothing, so that nothing that was typed is lost by it.
    if (tui::Dialog* const open_dialog = dialog()) {
        if (const auto* button = std::get_if<hit::OfButton>(&what)) {
            if (left) pressButton(button->index);
        } else if (const auto* field = std::get_if<hit::OfField>(&what)) {
            open_dialog->focusField(field->index);
            if (!left) insertIntoDialog(host_);
        }
        return;
    }
    if (auto* search = std::get_if<Search>(&layer_)) {
        if (std::holds_alternative<hit::OfSearch>(what)) {
            if (!left) {
                insertInto(search->line, host_);
                applySearch();
            }
            return;
        }
        // The search stays as it is, and the press does what it does.
        layer_ = {};
    }
    // Where a menu of a right click goes.
    const tui::Anchor pointer{.x = mouse.x, .below = mouse.y, .above = mouse.y};
    if (const auto* pane = std::get_if<hit::OfPane>(&what)) {
        pane_ = pane->pane;
    } else if (const auto* row = std::get_if<hit::OfRow>(&what)) {
        pane_ = Pane::List;
        // A row that is gone by now does nothing.
        view_.selection.focusRow(shownIds(*snapshot_, view_), row->id);
        list_.reveal = true;
        reportFocus();
        if (!left && view_.selection.focus() == row->id) openMenu(pointer);
    } else if (const auto* folder = std::get_if<hit::OfFolder>(&what)) {
        pane_ = Pane::Tree;
        const auto found = std::ranges::find(snapshot_->folders, folder->id, &FolderEntry::id);
        if (found != snapshot_->folders.end()) {
            showNode(static_cast<size_t>(found - snapshot_->folders.begin()));
            if (!left) openMenu(pointer);
        }
    } else if (std::holds_alternative<hit::OfHistory>(what)) {
        pane_ = Pane::Tree;
        showNode(snapshot_->folders.size());
        if (!left) openMenu(pointer);
    } else if (std::holds_alternative<hit::OfSearch>(what)) {
        if (left) startSearch();
    } else if (std::holds_alternative<hit::Undo>(what)) {
        if (left) command(Command::Undo);
    } else if (std::holds_alternative<hit::Help>(what)) {
        if (left) act(KeyAction::OpenHelp);
    }
}

void TuiScreen::draw(ftxui::Screen& screen) {
    screen.Clear();
    hits_.clear();
    caret_.reset();
    rows_laid_out_ = 0;
    log_entries_laid_out_ = 0;
    if (!snapshot_) return;
    const int width = screen.dimx();
    const int height = std::max(0, screen.dimy() - 1);  // above the status line

    // The panes, with one line between them.
    Area tree{.height = height};
    if (width >= kNarrow || pane_ == Pane::Tree) tree.width = std::min(kTreeWidth, width);
    const int left = tree.width > 0 ? tree.width + 1 : 0;
    Area list{.x = left, .width = std::max(0, width - left), .height = height};
    Area details{};
    const bool beside = details_ == Details::Beside && width >= kWide;
    if (details_ != Details::Hidden) {
        if (beside) {
            const int list_width = list.width * 7 / 10;
            details = {.x = left + list_width + 1, .width = list.width - list_width - 1, .height = height};
            list.width = list_width;
        } else {
            const int list_height = height * 6 / 10;
            if (height - list_height > 1) {
                details = {.x = left, .y = list_height + 1, .width = list.width, .height = height - list_height - 1};
                list.height = list_height;
            }
        }
    }
    const auto addPane = [this](Pane pane, const Area& area) {
        if (area.width > 0 && area.height > 0) hits_.push_back({.box = boxOf(area), .what = hit::OfPane{.pane = pane}});
    };
    addPane(Pane::Tree, tree);
    addPane(Pane::List, list);
    addPane(Pane::Details, details);

    const std::vector<const Row*> rows = shownRows(*snapshot_, view_);
    const auto total = static_cast<int>(rows.size());
    const auto focused =
            std::ranges::find_if(rows, [this](const Row* row) { return row->id == view_.selection.focus(); });
    list_.settle(std::max(0, list.height - 1), total,
                 focused == rows.end() ? -1 : static_cast<int>(focused - rows.begin()));
    tree_.settle(std::max(0, tree.height - 1), static_cast<int>(snapshot_->folders.size()) + 1,
                 static_cast<int>(currentNode()));
    details_seen_ = std::max(0, details.height - 1);

    auto* const search = std::get_if<Search>(&layer_);
    ftxui::Element right = listView(*snapshot_, view_, rows, pane_ == Pane::List, list_.top, list, hits_,
                                    rows_laid_out_, search != nullptr ? &search->line : nullptr, caret_);
    if (details.width > 0 && details.height > 0) {
        ftxui::Element text = detailsView(*snapshot_->translator, shownTask(*snapshot_, view_), details_scroll_,
                                          pane_ == Pane::Details, details, log_entries_laid_out_);
        if (beside) {
            right = ftxui::hbox({std::move(right), ftxui::separator(), std::move(text)});
        } else {
            right = ftxui::vbox({std::move(right), ftxui::separator(), std::move(text)});
        }
    }
    ftxui::Elements columns;
    if (tree.width > 0) {
        columns.push_back(treeView(*snapshot_, view_, pane_ == Pane::Tree, tree_.top, tree, hits_));
        if (left < width) columns.push_back(ftxui::separator());
    }
    if (list.width > 0) columns.push_back(std::move(right));

    ftxui::Elements lines;
    if (height > 0) lines.push_back(ftxui::hbox(std::move(columns)));
    lines.push_back(statusView(*snapshot_, view_, bindings_.label(KeyAction::OpenHelp),
                               {.y = height, .width = width, .height = 1}, hits_));
    ftxui::Render(screen, ftxui::vbox(std::move(lines)));
    // Above the status line, which keeps its notice.
    drawLayer(screen, {.width = width, .height = height});
}

tui::Anchor TuiScreen::atCursor(const tui::Menu& menu) const {
    const auto* const row = std::get_if<tui::RowTarget>(&menu.target);
    for (const Hit& hit : hits_) {
        bool of_menu = false;
        if (const auto* one = std::get_if<hit::OfRow>(&hit.what)) {
            of_menu = row != nullptr && one->id == row->row;
        } else if (const auto* folder = std::get_if<hit::OfFolder>(&hit.what)) {
            const auto* const target = std::get_if<tui::FolderTarget>(&menu.target);
            of_menu = target != nullptr && folder->id == target->folder;
        } else if (std::holds_alternative<hit::OfHistory>(hit.what)) {
            of_menu = std::holds_alternative<tui::HistoryTarget>(menu.target);
        }
        // Behind the blank and the mark of a row.
        if (of_menu) return {.x = hit.box.x_min + 3, .below = hit.box.y_min + 1, .above = hit.box.y_min};
    }
    return {};
}

void TuiScreen::drawLayer(ftxui::Screen& screen, const Area& room) {
    if (const auto* menu = std::get_if<tui::Menu>(&layer_)) {
        const tui::Anchor at = menu->at ? *menu->at : atCursor(*menu);
        drawMenu(screen, *menu, menuEntries(*menu, view_, *snapshot_, bindings_), room, at, hits_);
    } else if (auto* picker = std::get_if<tui::Picker>(&layer_)) {
        drawPicker(screen, *picker, *snapshot_, view_.folder, room, hits_);
    } else if (auto* help = std::get_if<tui::Help>(&layer_)) {
        drawHelp(screen, *help, *snapshot_->translator, bindings_, program_, room, hits_);
    } else if (tui::Dialog* const open_dialog = dialog()) {
        open_dialog->draw(screen, open_dialog->content(*snapshot_, bindings_.label(KeyAction::Undo)), room, hits_,
                          caret_);
    }
}

}  // namespace dwso
