#ifndef DWSO_TUI_TUI_SCREEN_H_
#define DWSO_TUI_TUI_SCREEN_H_

#include <cstddef>
#include <ftxui/screen/screen.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "contract/event.h"
#include "contract/snapshot.h"
#include "front/command.h"
#include "front/program_info.h"
#include "front/queue_view.h"
#include "front/selection.h"
#include "tui/input.h"
#include "tui/keys.h"
#include "tui/view/details.h"
#include "tui/view/parts.h"

// The main screen of the terminal interface: what is shown and where the keys are, what an event of the core changes,
// and what a key, the mouse or a paste does.

namespace dwso {

// The cell at which the terminal is to show its cursor.
struct Caret {
    int x = 0;
    int y = 0;
};

class TuiScreen {
public:
    // `warn` gets what the log is to have.
    TuiScreen(CommandHost& host, ProgramInfo program, std::function<void(std::string_view)> warn);

    void onEvent(const UiEvent& event);
    void onInput(const InputEvent& event);
    // The frame for a screen of this size. Nothing is drawn before the first snapshot.
    void draw(ftxui::Screen& screen);
    // Of the frame drawn last; nothing while no text is typed, which this screen has no field for.
    std::optional<Caret> caret() const { return std::nullopt; }
    // A snapshot is there, so that there is something to draw.
    bool ready() const { return snapshot_ != nullptr; }
    // The user quit, or the core asked to.
    bool ended() const { return ended_; }

    // What the frame drawn last had to lay out. Neither grows with the lists.
    size_t rowsLaidOut() const { return rows_laid_out_; }
    size_t logEntriesLaidOut() const { return log_entries_laid_out_; }

private:
    enum class Details { Below, Beside, Hidden };

    // The place that is shown of the tree or the list.
    struct Scroll {
        int top = 0;
        int seen = 0;  // the rows of the frame drawn last
        // The next frame moves the place so that the cursor is seen.
        bool reveal = false;
        // The cursor was among the rows of the frame drawn last. A place that was scrolled away from it stays when a
        // snapshot arrives.
        bool cursor_seen = false;

        void settle(int rows, int total, int cursor);
    };

    void takeSnapshot(std::shared_ptr<const Snapshot> snapshot);
    // Takes what is shown now into the selection, puts the cursor on a row when there is one, and tells the core when
    // the focus changed.
    void followList();
    void reportFocus();
    // Runs a command on the marked rows when the cursor is on one of them, else on the row under the cursor.
    void command(Command command);
    void act(KeyAction action);
    void move(Step step);
    // Shows the folder or History at this place of the tree, which has History behind the folders.
    void showNode(size_t node);
    size_t currentNode() const;
    void movePage(int direction);
    void focusPane(int direction);
    void toggleDetails();
    void cycleDetails();
    void paste(const input::Paste& paste);
    void onMouse(const input::Mouse& mouse);

    CommandHost& host_;
    ProgramInfo program_;
    std::function<void(std::string_view)> warn_;
    std::shared_ptr<const Snapshot> snapshot_{};
    QueueView view_{};
    KeyBindings::Table table_{};  // from which the bindings were built
    KeyBindings bindings_;
    Pane pane_ = Pane::List;
    Details details_ = Details::Below;
    Details shown_details_ = Details::Below;  // where the details come back to after they were hidden
    Scroll tree_{};
    Scroll list_{};
    DetailsScroll details_scroll_{};
    int details_seen_ = 0;     // the lines of the text in the frame drawn last
    std::vector<Hit> hits_{};  // of the frame drawn last, those on top last
    size_t rows_laid_out_ = 0;
    size_t log_entries_laid_out_ = 0;
    bool ended_ = false;
};

}  // namespace dwso

#endif  // DWSO_TUI_TUI_SCREEN_H_
