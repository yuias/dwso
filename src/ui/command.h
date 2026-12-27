#ifndef DWSO_UI_COMMAND_H_
#define DWSO_UI_COMMAND_H_

#include <string_view>

#include "contract/snapshot.h"
#include "ui/screen.h"
#include "ui/view_state.h"

// The commands of the window. The toolbar, the keys and the menus all ask here whether a command can run and run it
// here, so that they cannot disagree.

namespace dwso {

enum class Command {
    AddDialog,
    Paste,
    NewFolder,
    OpenSettings,
    Quit,
    Undo,
    Edit,
    CopyUrl,
    OpenFolder,
    Delete,
    MoveUp,
    MoveDown,
    MoveTop,
    MoveBottom,
    SelectAll,
    ClearSelection,
    ToggleDetails,
    ToggleLog,
    Toggle,
    Retry,
    ResumeAll,
    PauseAll,
    Shortcuts,
    About,
    StartFolder,
    StopFolder,
    DeleteFolderTasks,
    ClearHistory
};

// The id of the name of a command in the message files.
std::string_view commandTextId(Command command);

// Whether the command would do something for the selection in the list that is shown.
bool canRun(Command command, const ViewState& state, const Snapshot& snapshot);
// Does what the command does, if it can run. The notice of the action before goes away then.
void run(Command command, ViewState& state, const Snapshot& snapshot, WindowHost& host);

}  // namespace dwso

#endif  // DWSO_UI_COMMAND_H_
