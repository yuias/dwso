#ifndef DWSO_CLI_ROUTE_H_
#define DWSO_CLI_ROUTE_H_

#include <chrono>
#include <expected>
#include <functional>
#include <optional>
#include <string>

#include "base/error.h"
#include "cli/arguments.h"
#include "cli/error.h"
#include "cli/streams.h"
#include "cli/writer.h"
#include "model/messages.h"
#include "platform/windows/pipe_client.h"

// Which process runs a command, the request that a daemon gets for it, and what is written for the reply. A command
// that runs in its own process gets the same replies from a Host there, so both ways print and end alike. One that
// changes a file there holds the writer lock meanwhile.

namespace dwso {

enum class Route {
    Routed,   // sent to the running daemon; without one it runs in the own process
    Own,      // always in the own process, also beside a daemon: it reads the files only
    Refused,  // not while a daemon runs, which would overwrite what it writes
    Daemon,   // only with a daemon
};

Route routeOf(const Command& command);

// What runs a command in its own process. `None`: it never runs there.
enum class Handler { Downloads, Files, Logs, Bridge, Scripts, None };

Handler handlerOf(const Command& command);

// The request that the command stands for. An argument that is wrong is invalid input.
std::expected<Request, CliError> requestFor(const Command& command);

// Writes what the reply to the request of the command says, and gives the exit code.
int printReply(const Command& command, const Response& reply, const Streams& io);

// The daemon behind one pipe name, as a command talks to it.
struct DaemonLink {
    std::function<DaemonProbe()> probe;
    // Without a limit the reply is waited for as long as the daemon takes.
    std::function<std::expected<Response, PipeError>(const Request&, std::optional<std::chrono::milliseconds>)> send;
    // Of `daemon stop`, which probes until the daemon is gone.
    std::function<std::chrono::steady_clock::time_point()> now;
    std::function<void()> pause;
};

struct CommandContext {
    std::expected<std::string, Error> pipe_name;
    std::function<DaemonLink(const std::string&)> connect;
    TakeWriterLock take_writer_lock;
    std::function<int(const Command&)> run_here;  // in this process
    Streams io;
};

// Sends the command to the daemon, refuses it, or runs it here, and gives the exit code.
int runCommand(const Command& command, const CommandContext& context);

}  // namespace dwso

#endif  // DWSO_CLI_ROUTE_H_
