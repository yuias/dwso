#ifndef DWSO_CLI_SCRIPT_COMMANDS_H_
#define DWSO_CLI_SCRIPT_COMMANDS_H_

#include <string>

#include "base/paths.h"
#include "base/time.h"
#include "cli/arguments.h"
#include "cli/streams.h"
#include "log/app_log.h"

// The commands on scripts that need no engine: `script list` and `script test`, which read the files only, and `script
// reload` without a daemon.

namespace dwso {

struct ScriptContext {
    ConfigDir config_dir;
    std::string default_directory;   // of a configuration that names none
    AppLog& log;                     // gets what a script under test logs
    MonotonicClock now = steadyNow;  // for the time limit of `script test`
};

// Of a command whose handlerOf is Scripts.
CommandResult runScriptCommand(const Command& command, const ScriptContext& context);

}  // namespace dwso

#endif  // DWSO_CLI_SCRIPT_COMMANDS_H_
