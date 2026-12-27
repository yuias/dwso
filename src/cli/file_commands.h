#ifndef DWSO_CLI_FILE_COMMANDS_H_
#define DWSO_CLI_FILE_COMMANDS_H_

#include <string>

#include "base/paths.h"
#include "cli/arguments.h"
#include "cli/streams.h"
#include "model/config.h"

// The commands on config.toml and queue.json that run without an engine, which would refuse duplicates, start downloads
// and change records that these commands keep as they are. A file that did not load is not overwritten, a command that
// is refused changes nothing, and no downloaded file is written or deleted.

namespace dwso {

struct FileContext {
    ConfigDir config_dir;
    std::string default_directory;  // of a configuration that names none
};

// Of a command whose handlerOf is Files.
CommandResult runFileCommand(const Command& command, const FileContext& context);

// What `import config` and `test reset-config` do with the default folder before `next` replaces config.toml: with
// `replace` nothing, else the one of `current` takes the place of that of `next`, so that the downloads in it keep
// their folder. `current` is null when config.toml did not load, because the folder in memory is then not that of the
// user. Gives the line that says what was done.
std::string carryDefaultFolder(bool replace, const Config* current, Config& next);

}  // namespace dwso

#endif  // DWSO_CLI_FILE_COMMANDS_H_
