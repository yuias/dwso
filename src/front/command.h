#ifndef DWSO_FRONT_COMMAND_H_
#define DWSO_FRONT_COMMAND_H_

#include <expected>
#include <string>
#include <string_view>

#include "contract/intent.h"
#include "contract/notice.h"
#include "contract/snapshot.h"
#include "front/queue_view.h"

// The commands of the front ends. Whatever offers a command asks here whether it can run and runs it here, so that
// buttons, keys and menus cannot disagree.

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

// Why the clipboard gave nothing.
enum class ClipboardError { InUse, TooLarge };

// What the user is told then.
Notice clipboardNotice(ClipboardError error);

// What a command needs from the front end that runs it.
class CommandHost {
public:
    virtual ~CommandHost() = default;
    virtual void send(Intent intent) = 0;
    // What a paste gets.
    virtual std::expected<UrlInput, ClipboardError> readUrls() = 0;
    virtual bool writeClipboard(std::string_view text) = 0;
};

// Whether the command would do something for the selection in the list that is shown.
bool canRun(Command command, const QueueView& view, const Snapshot& snapshot);
// Does what the command does, if it can run. The notice of the action before goes away then. False for a command that
// can run and that the front end has to carry out: Quit, those that open a dialog (New folder among them) and those
// that show or hide a pane.
bool run(Command command, QueueView& view, const Snapshot& snapshot, CommandHost& host);

// The same two for a command of the menu of a folder, which need not be the one that is shown.
bool canRunIn(const std::string& folder, Command command, const Snapshot& snapshot);
bool runIn(const std::string& folder, Command command, QueueView& view, const Snapshot& snapshot, CommandHost& host);

// Whether the selected downloads can move to another folder.
bool canChangeFolder(const QueueView& view, const Snapshot& snapshot);
// Moves them. Nothing happens for the folder that they are in and for a folder that is gone.
void changeFolder(const std::string& folder, QueueView& view, const Snapshot& snapshot, CommandHost& host);

}  // namespace dwso

#endif  // DWSO_FRONT_COMMAND_H_
