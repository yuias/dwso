#ifndef DWSO_UI_VIEW_TOOLBAR_H_
#define DWSO_UI_VIEW_TOOLBAR_H_

#include <optional>

#include "contract/snapshot.h"
#include "front/command.h"
#include "ui/frame.h"
#include "ui/geometry.h"
#include "ui/screen.h"
#include "ui/scroll.h"
#include "ui/view_state.h"

namespace dwso {

// The buttons of the commands, the number box of the limit, and at the end the button of the settings.
void drawToolbar(Frame& frame, const Rect& area, ViewState& state);
// The command of a button of the toolbar; nothing for another element.
std::optional<Command> toolbarCommand(const ElementId& id);

// Puts the limit into its box: the number that was sent, while no snapshot has it, else that of the snapshot.
void restoreLimit(ViewState& state, const Snapshot& snapshot);
// The box was left: sends a new number. Anything else gives way to the limit.
void commitLimit(ViewState& state, const Snapshot& snapshot, WindowHost& host);

}  // namespace dwso

#endif  // DWSO_UI_VIEW_TOOLBAR_H_
