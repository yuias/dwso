#ifndef DWSO_UI_COMMAND_H_
#define DWSO_UI_COMMAND_H_

#include <string>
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

// Whether the command asks something before it acts, so that its label gets an ellipsis.
bool opensDialog(Command command);

// Whether the command would do something for the selection in the list that is shown.
bool canRun(Command command, const ViewState& state, const Snapshot& snapshot);
// Does what the command does, if it can run. The notice of the action before goes away then. False for a command that
// can run and that the window has to carry out: Quit and those that open a dialog, New folder among them.
bool run(Command command, ViewState& state, const Snapshot& snapshot, WindowHost& host);

// The same two for a command of the menu of a folder, which need not be the one that is shown.
bool canRunIn(const std::string& folder, Command command, const Snapshot& snapshot);
bool runIn(const std::string& folder, Command command, ViewState& state, const Snapshot& snapshot, WindowHost& host);

// Whether the selected downloads can move to another folder.
bool canChangeFolder(const ViewState& state, const Snapshot& snapshot);
// Moves them. Nothing happens for the folder that they are in and for a folder that is gone.
void changeFolder(const std::string& folder, ViewState& state, const Snapshot& snapshot, WindowHost& host);

}  // namespace dwso

#endif  // DWSO_UI_COMMAND_H_
