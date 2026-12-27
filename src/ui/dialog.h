#ifndef DWSO_UI_DIALOG_H_
#define DWSO_UI_DIALOG_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "contract/event.h"
#include "contract/snapshot.h"
#include "ui/event.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/look.h"
#include "ui/look_tokens.h"
#include "ui/panel.h"
#include "ui/screen.h"
#include "ui/scroll.h"

// What every dialog is made of: a card over a scrim with a title, a close button, a body of blocks and a footer of
// buttons.

namespace dwso {

class TextField;

struct DialogButton {
    std::string label{};
    bool primary = false;
    bool enabled = true;
    bool left = false;  // at the start of the footer instead of its end
    std::string tooltip{};
};

// A part of the body. Its height is known before anything is drawn, because the card is centred by its height.
struct Block {
    float gap = 0;  // above it; not used for the first block
    float height = 0;
    std::function<void(Frame&, const Rect&)> draw;
};

// What a dialog shows in one frame.
struct DialogView {
    std::string title{};
    std::vector<Block> body{};
    std::vector<DialogButton> buttons{};
    size_t default_button = 0;
    bool wide = false;
    std::optional<Size> fixed{};  // a card of this size, whose body is one block that takes the room
};

struct DialogContext {
    const Snapshot& snapshot;
    WindowHost& host;
    uint64_t& requests;  // counts the requests whose answers must be told apart
};

enum class After { Stay, Close };

// The open list of a select, and the element of the select that it belongs to.
struct SelectList {
    Panel* panel = nullptr;
    ElementId anchor{};
};

// Where the keys of a dialog are.
struct DialogFocus {
    std::optional<ElementId> id{};
    bool ring = false;  // shown after Tab moved the focus, not after a click
};

class Dialog {
public:
    virtual ~Dialog() = default;
    // `width` is the inside width of a card that is neither wide nor fixed: the blocks of such a card are measured with
    // it. Every block is drawn into a rectangle of the real width.
    virtual DialogView view(Frame& frame, float width) = 0;
    virtual After press(size_t button, DialogContext& context) = 0;
    // A click on an element of the body.
    virtual void click(const ElementId& /*id*/, DialogContext& /*context*/) {}
    // A key that no field used. True when the dialog used it.
    virtual bool key(const KeyEvent& /*event*/, const std::optional<ElementId>& /*focus*/, DialogContext& /*context*/) {
        return false;
    }
    virtual After onSnapshot(const Snapshot& /*snapshot*/) { return After::Stay; }
    virtual After onEvent(const UiEvent& /*event*/, DialogContext& /*context*/) { return After::Stay; }
    // A field that wants the focus, given once.
    virtual std::optional<ElementId> takeFocus() { return std::nullopt; }
    // For the fields of the dialog, after each new look.
    virtual void setStyle(const Look& /*look*/) {}
    // The open list of a select, which lies above everything. While there is one, it gets every key: what key() does
    // not use goes to Windows, which gives the characters to typed().
    virtual std::optional<SelectList> list() { return std::nullopt; }
    // Closes the list without a choice.
    virtual void closeList() {}
    // A dialog to be opened above this one, given once after a click on an element or a button.
    virtual std::unique_ptr<Dialog> takeDialog() { return nullptr; }
    // Characters that were typed while no field had the keys.
    virtual void typed(std::string_view /*text*/, DialogContext& /*context*/) {}

    // Of the body of a card that is higher than its room. It is kept here, because it outlives the frames.
    ScrollState& bodyScroll() { return body_scroll_; }

private:
    ScrollState body_scroll_{};
};

// The scrim over the room below the title bar and the card of the dialog in the middle of it. A card that would be
// higher than the room scrolls its body, and its title and buttons stay. The footer buttons have the ids {"button",
// "<index>"}, the close button {"dialog-close"} and the scroll area {"dialog-scroll"}. Gives the button that Enter
// runs.
size_t drawDialog(Frame& frame, const Rect& room, Dialog& dialog);

// The open list of a select below the rectangle of the select, or above it where there is more room, with at most 10
// lines. Its lines have the ids {"option", "<index>"}.
void drawSelectList(Frame& frame, const Rect& room, const Rect& anchor, Panel& panel);

// Blocks that several dialogs use.

struct Field {
    ElementId id{};
    std::string label{};
    TextField* field = nullptr;
    std::string message{};  // of a value that is refused
    std::string hint{};     // shown when there is no message
    std::string tooltip{};
};
// The label, the field and the sentence under it. Marks the field as invalid while there is a message.
std::vector<Block> fieldBlocks(Frame& frame, float width, Field field);
// Wrapped text; `hint` is for a remark, which is small and muted.
Block paragraph(Frame& frame, float width, std::string_view text, bool hint = false);
// A name and its value in two columns. The value is cut where it is too long, and `key` tells it from the others.
Block fact(Frame& frame, std::string key, std::string name, std::string value, bool muted = false);
// A message about what the dialog does that does not stop it.
Block note(Frame& frame, float width, std::string text);

}  // namespace dwso

#endif  // DWSO_UI_DIALOG_H_
