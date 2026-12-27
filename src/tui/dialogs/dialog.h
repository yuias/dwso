#ifndef DWSO_TUI_DIALOGS_DIALOG_H_
#define DWSO_TUI_DIALOGS_DIALOG_H_

#include <cstddef>
#include <cstdint>
#include <ftxui/screen/screen.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "contract/event.h"
#include "contract/snapshot.h"
#include "front/command.h"
#include "tui/keys.h"
#include "tui/line_edit.h"
#include "tui/view/parts.h"

// What every dialog is made of: a card with a title, a body of fields and lines, and buttons.

namespace dwso::tui {

struct DialogText {
    enum class Tone { Plain, Muted, Error };
    std::string text{};  // wrapped
    Tone tone = Tone::Plain;
};
// The name of a file, in one line that keeps its extension.
struct DialogName {
    std::string name{};
};
// A name and its value in two columns.
struct DialogFact {
    std::string name{};
    std::string value{};
};
// A label, the field that it has the number of, and what is said under it.
struct DialogField {
    std::string label{};
    size_t field = 0;
    std::string message{};      // of a value that is refused
    std::string hint{};         // shown when there is no message
    std::string placeholder{};  // in an empty field
};
struct DialogGap {};
using DialogPart = std::variant<DialogText, DialogName, DialogFact, DialogField, DialogGap>;

struct DialogContent {
    std::string title{};
    std::vector<DialogPart> body{};
    std::vector<std::string> buttons{};
};

struct DialogContext {
    const Snapshot& snapshot;
    CommandHost& host;
    uint64_t& requests;  // counts the requests whose answers must be told apart
};

enum class After { Stay, Close };

// The keys are on a field or on a button. A dialog without fields has none that could be moved: its keys are those
// that the configuration binds in a dialog.
class Dialog {
public:
    virtual ~Dialog() = default;

    // What the dialog shows now. `undo_key` is the key of Undo, empty when there is none.
    virtual DialogContent content(const Snapshot& snapshot, std::string_view undo_key) const = 0;
    virtual After press(size_t button, DialogContext& context) = 0;
    virtual After onSnapshot(const Snapshot& /*snapshot*/) { return After::Stay; }
    virtual void onEvent(const UiEvent& /*event*/) {}
    // After each change of a field.
    virtual void edited() {}

    After onKey(const KeyPress& key, const KeyBindings& bindings, DialogContext& context);
    // The field with the keys, for text that comes from the clipboard; null when no field has them.
    LineEdit* focusedField();
    void focusField(size_t field);
    void scroll(int lines) { top_ += lines; }

    // Over what is there, in the middle of `room`. `caret` gets that of the field with the keys.
    void draw(ftxui::Screen& screen, const DialogContent& content, const Area& room, std::vector<Hit>& hits,
              std::optional<Caret>& caret);

protected:
    virtual size_t fieldCount() const { return fields_.size(); }
    virtual size_t buttonCount() const = 0;
    virtual size_t defaultButton() const = 0;

    std::vector<LineEdit> fields_{};
    size_t focus_ = 0;  // the fields, then the buttons
    // The next frame scrolls the field with the keys into view.
    bool reveal_ = true;
    int top_ = 0;  // the first line of the body that is seen

private:
    int seen_ = 0;  // the lines of the body in the frame drawn last
};

}  // namespace dwso::tui

#endif  // DWSO_TUI_DIALOGS_DIALOG_H_
