#ifndef DWSO_CLI_TASK_COMMANDS_H_
#define DWSO_CLI_TASK_COMMANDS_H_

#include <functional>

#include "cli/arguments.h"
#include "cli/streams.h"
#include "engine/engine.h"
#include "log/app_log.h"

// The commands on downloads without a daemon: an engine in this process, without auto start, and a Host on it that
// starts nothing on an `add`.

namespace dwso {

struct OwnContext {
    std::function<EngineOptions()> engine;  // called only for a command that loads the files
    AppLog& log;
    Streams io;
    // Between two looks of `start --wait` at its download.
    std::function<void()> pause;
};

// Of a command whose handlerOf is Downloads. Gives the exit code.
int runOwnCommand(const Command& command, const OwnContext& context);

}  // namespace dwso

#endif  // DWSO_CLI_TASK_COMMANDS_H_
