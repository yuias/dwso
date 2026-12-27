#include "ui/dialogs/quit.h"

#include <string>

#include "contract/translator.h"
#include "ui/closing.h"

namespace dwso {
namespace {

constexpr size_t kCancelButton = 0;
constexpr size_t kQuitButton = 1;

}  // namespace

DialogView QuitDialog::view(Frame& frame, float width) {
    const Translator& t = *frame.snapshot.translator;
    const size_t running = inFlight(frame.snapshot);
    const std::string note = running == 1 ? t.text("gui-quit-note-single")
                                          : t.text("gui-quit-note-multiple", {{"count", std::to_string(running)}});
    return {.title = t.text("gui-quit-title"),
            .body = {paragraph(frame, width, note)},
            .buttons = {{.label = t.text("dialog-choice-cancel"), .primary = true}, {.label = t.text("gui-cmd-quit")}},
            .default_button = kCancelButton};
}

After QuitDialog::press(size_t button, DialogContext& context) {
    // At once, without a word to the core first: what was sent before is run while the controller stops.
    if (button == kQuitButton) context.host.closeWindow();
    return After::Close;
}

After QuitDialog::onSnapshot(const Snapshot& snapshot) {
    // There is nothing left to ask about.
    return inFlight(snapshot) == 0 ? After::Close : After::Stay;
}

}  // namespace dwso
