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

void TuiScreen::Scroll::settle(int rows, int total, int cursor) {
    if ((reveal || rows != seen) && cursor >= 0) top = scrolledTo(top, cursor, rows);
    top = std::clamp(top, 0, std::max(0, total - rows));
    seen = rows;
    reveal = false;
    cursor_seen = cursor >= top && cursor < top + rows;
}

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
        if (const std::optional<KeyAction> action = bindings_.resolve(KeyContext::Normal, *key)) act(*action);
        return;
    }
    if (!snapshot_) return;
    if (const auto* pasted = std::get_if<input::Paste>(&event)) {
        paste(*pasted);
    } else {
        onMouse(std::get<input::Mouse>(event));
    }
}

void TuiScreen::command(Command command) {
    QueueView acting = view_;
    acting.selection = view_.selection.orFocus();
    // False for a command that the screen carries out itself, none of which comes here.
    run(command, acting, *snapshot_, host_);
    view_.notice = acting.notice;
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
        // These open a menu, a picker or a dialog, which the screen does not have yet.
        case KeyAction::AddDownload:
        case KeyAction::DeleteDownload:
        case KeyAction::OpenContextMenu:
        case KeyAction::EditItem:
        case KeyAction::OpenSearch:
        case KeyAction::OpenHelp:
        case KeyAction::OpenSettings:
        case KeyAction::SwitchFolder:
        // Not bound on the main screen, or handled above.
        case KeyAction::Back:
        case KeyAction::ConfirmYes:
        case KeyAction::ConfirmNo:
        case KeyAction::Quit: break;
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
    run(Command::Paste, view_, *snapshot_, pasted);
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
        const Hit* const hit = under([](const Hit& h) { return std::holds_alternative<hit::OfPane>(h.what); });
        if (hit == nullptr) return;
        const int lines = mouse.kind == input::Mouse::Kind::WheelUp ? -kWheelLines : kWheelLines;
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

    const Hit* const hit = under([](const Hit&) { return true; });
    if (hit == nullptr) return;
    const bool left = mouse.kind == input::Mouse::Kind::Left;
    const Target what = hit->what;
    if (const auto* pane = std::get_if<hit::OfPane>(&what)) {
        pane_ = pane->pane;
    } else if (const auto* row = std::get_if<hit::OfRow>(&what)) {
        pane_ = Pane::List;
        // A row that is gone by now does nothing.
        view_.selection.focusRow(shownIds(*snapshot_, view_), row->id);
        list_.reveal = true;
        reportFocus();
    } else if (const auto* folder = std::get_if<hit::OfFolder>(&what)) {
        pane_ = Pane::Tree;
        const auto found = std::ranges::find(snapshot_->folders, folder->id, &FolderEntry::id);
        if (left && found != snapshot_->folders.end()) {
            showNode(static_cast<size_t>(found - snapshot_->folders.begin()));
        }
    } else if (std::holds_alternative<hit::OfHistory>(what)) {
        pane_ = Pane::Tree;
        if (left) showNode(snapshot_->folders.size());
    } else if (std::holds_alternative<hit::Undo>(what)) {
        if (left) command(Command::Undo);
    } else {
        if (left) act(KeyAction::OpenHelp);
    }
}

void TuiScreen::draw(ftxui::Screen& screen) {
    screen.Clear();
    hits_.clear();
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

    ftxui::Element right =
            listView(*snapshot_, view_, rows, pane_ == Pane::List, list_.top, list, hits_, rows_laid_out_);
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
}

}  // namespace dwso
