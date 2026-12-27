#ifndef DWSO_CLI_LOG_COMMANDS_H_
#define DWSO_CLI_LOG_COMMANDS_H_

#include <chrono>
#include <functional>
#include <string>
#include <string_view>

#include "base/paths.h"
#include "base/time.h"
#include "cli/arguments.h"
#include "log/app_log.h"

// `logs`, `history` and `stats`, which read the application log, the completion log and the queue. `logs` writes no
// file at all, so that the last lines that it shows are not its own.

namespace dwso {

struct LogContext {
    ConfigDir config_dir;
    std::string default_directory;  // of a configuration that names none
    AppLog& log;                    // for a line of the completion log that cannot be read
    // Standard output and standard error. `out` gives false once the reader has closed.
    std::function<bool(std::string_view)> out;
    std::function<void(std::string_view)> err;
    // Between two looks of `logs -f` at the log; true when it is to end.
    std::function<bool()> wait;
    std::function<Timestamp()> clock = now;
    // The date of a moment in the time zone of the PC, which the files of the completion log are named by.
    std::function<std::chrono::year_month_day(Timestamp)> local_date = localDate;
};

// Of a command whose handlerOf is Logs. Gives the exit code.
int runLogCommand(const Command& command, const LogContext& context);

}  // namespace dwso

#endif  // DWSO_CLI_LOG_COMMANDS_H_
