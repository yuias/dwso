// Which process runs a command, and the talk with a daemon whose answers the test gives, as it does those of the
// writer lock.

#include "cli/route.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstddef>
#include <deque>
#include <expected>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "cli/arguments.h"
#include "cli/writer.h"
#include "model/messages.h"

namespace dwso {
namespace {

using Limit = std::optional<std::chrono::milliseconds>;
using Answer = std::expected<Response, PipeError>;
using namespace std::chrono_literals;

constexpr const char* kPipe = R"(\\.\pipe\dwso-test-route)";
constexpr const char* kId = "0f8fad5b-d9cb-469f-a165-70867728950e";

const DaemonProbe kRunning{.kind = DaemonProbe::Kind::Running, .pid = 77};
const DaemonProbe kNotRunning{.kind = DaemonProbe::Kind::NotRunning};
const DaemonProbe kUnreachable{.kind = DaemonProbe::Kind::Unreachable, .detail = "no answer"};

// A daemon and a command that talks to it. The time passes only between two probes of `daemon stop`.
struct Routing {
    int run(const Command& command) {
        output.clear();
        errors.clear();
        ran_here.clear();
        const auto connect = [this](const std::string& name) {
            connected_to = name;
            return DaemonLink{.probe = [this] { return probe(); },
                              .send = [this](const Request& request, Limit limit) -> Answer {
                                  sent.push_back(request);
                                  held_when_sent = held;
                                  limits.push_back(limit);
                                  return answer(request);
                              },
                              .now = [this] { return time; },
                              .pause = [this] { time += 200ms; }};
        };
        const auto take_lock = [this](std::chrono::milliseconds wait) -> std::expected<WriterHold, Error> {
            ++lock_asked;
            lock_wait = wait;
            if (lock_error) return std::unexpected(*lock_error);
            if (!lock_free) return WriterHold();
            held = true;
            return WriterHold(this, [this](Routing* /*routing*/) { held = false; });
        };
        const auto run_here = [this](const Command& here) {
            held_when_run = held;
            ran_here.emplace_back(std::visit([](const auto& body) { return body.kName; }, here));
            return 0;
        };
        const Streams io{.out = [this](std::string_view text) { output += text; },
                         .err = [this](std::string_view text) { errors += text; }};
        return runCommand(
                command,
                {.pipe_name = pipe, .connect = connect, .take_writer_lock = take_lock, .run_here = run_here, .io = io});
    }

    // The probes in turn; the last one stays.
    DaemonProbe probe() {
        ++probed;
        DaemonProbe next = probes.front();
        if (probes.size() > 1) probes.pop_front();
        return next;
    }

    std::expected<std::string, Error> pipe = kPipe;
    std::deque<DaemonProbe> probes{kRunning};
    std::function<Answer(const Request&)> answer = [](const Request&) -> Answer { return response::Ok{"done"}; };

    bool lock_free = true;  // false: another keeps it for as long as the command waits
    std::optional<Error> lock_error;

    std::string connected_to;
    int lock_asked = 0;
    std::chrono::milliseconds lock_wait{};
    bool held = false;
    bool held_when_run = false;
    bool held_when_sent = false;
    int probed = 0;
    std::vector<Request> sent;
    std::vector<Limit> limits;
    std::vector<std::string> ran_here;
    std::chrono::steady_clock::time_point time{};
    std::string output;
    std::string errors;
};

const Uuid kTask = Uuid::parse(kId).value();

template <size_t... Index>
std::vector<Command> everyCommand(std::index_sequence<Index...> /*indices*/) {
    return {Command(std::in_place_index<Index>)...};
}

TEST_CASE("Each command has its kind") {
    const std::vector<std::pair<Command, Route>> kinds{
            {command::Add{}, Route::Routed},
            {command::BatchAdd{}, Route::Refused},
            {command::List{}, Route::Routed},
            {command::Status{}, Route::Routed},
            {command::Start{}, Route::Routed},
            {command::Pause{}, Route::Routed},
            {command::Remove{}, Route::Routed},
            {command::StartAll{}, Route::Routed},
            {command::PauseAll{}, Route::Routed},
            {command::Wait{}, Route::Routed},
            {command::Modify{}, Route::Routed},
            {command::Priority{}, Route::Routed},
            {command::Move{}, Route::Routed},
            {command::Clear{}, Route::Refused},
            {command::ConfigGet{}, Route::Own},
            {command::ConfigSet{}, Route::Routed},
            {command::ConfigShow{}, Route::Own},
            {command::FolderList{}, Route::Own},
            {command::FolderShow{}, Route::Own},
            {command::FolderCreate{}, Route::Refused},
            {command::FolderConfig{}, Route::Refused},
            {command::FolderDelete{}, Route::Refused},
            {command::ExportQueue{}, Route::Own},
            {command::ExportConfig{}, Route::Own},
            {command::ImportQueue{}, Route::Refused},
            {command::ImportConfig{}, Route::Refused},
            {command::Logs{}, Route::Own},
            {command::History{}, Route::Own},
            {command::Stats{}, Route::Own},
            {command::DebugManagerState{}, Route::Own},
            {command::DebugFolderSlots{}, Route::Own},
            {command::DebugTask{}, Route::Own},
            {command::DebugValidateConfig{}, Route::Own},
            {command::DebugCheckQueue{}, Route::Own},
            {command::TestGenerateTasks{}, Route::Refused},
            {command::TestResetQueue{}, Route::Refused},
            {command::TestResetConfig{}, Route::Refused},
            {command::BridgeInstall{}, Route::Own},
            {command::BridgeUninstall{}, Route::Own},
            {command::BridgeStatus{}, Route::Own},
            {command::DaemonPing{}, Route::Daemon},
            {command::DaemonStatus{}, Route::Daemon},
            {command::DaemonStop{}, Route::Daemon},
            {command::ScriptList{}, Route::Own},
            {command::ScriptEnable{}, Route::Routed},
            {command::ScriptDisable{}, Route::Routed},
            {command::ScriptTest{}, Route::Own},
            {command::ScriptReload{}, Route::Routed},
    };
    std::set<size_t> listed;
    for (const auto& [command, kind] : kinds) {
        INFO("command " << command.index());
        CHECK(routeOf(command) == kind);
        listed.insert(command.index());
    }
    CHECK(listed.size() == std::variant_size_v<Command>);
}

TEST_CASE("Without a daemon the commands run here, except those for a daemon") {
    Routing routing;
    routing.probes = {kNotRunning};
    for (const Command& command : {Command(command::List{}), Command(command::Clear{.status = "error"})}) {
        CHECK(routing.run(command) == 0);
        CHECK(routing.ran_here.size() == 1);
    }
    CHECK(routing.run(command::DaemonPing{}) == 5);
    CHECK(routing.errors == "Error: dwso is not running\n");
    CHECK(routing.ran_here.empty());
    CHECK(routing.connected_to == kPipe);
    CHECK(routing.sent.empty());
}

TEST_CASE("Beside a daemon a command is sent, refused or run here") {
    Routing routing;
    CHECK(routing.run(command::PauseAll{}) == 0);
    CHECK(routing.sent == std::vector<Request>{request::PauseAll{}});
    CHECK(routing.output == "done\n");
    CHECK(routing.ran_here.empty());

    CHECK(routing.run(command::Clear{.status = "error"}) == 4);
    CHECK(routing.errors ==
          "Error: dwso is running (pid 77) for this config directory; stop it first with `dwso daemon stop`\n");
    CHECK(routing.ran_here.empty());

    const int probed = routing.probed;
    CHECK(routing.run(command::ConfigShow{}) == 0);
    CHECK(routing.ran_here == std::vector<std::string>{"config show"});
    CHECK(routing.probed == probed);
    CHECK(routing.sent.size() == 1);
}

TEST_CASE("A daemon that does not answer gives 5, before the arguments are looked at") {
    Routing routing;
    routing.probes = {kUnreachable};
    for (const Command& command : {Command(command::Pause{.id = "no id"}), Command(command::Clear{.status = "error"}),
                                   Command(command::DaemonStop{})}) {
        CHECK(routing.run(command) == 5);
        CHECK(routing.errors == "Error: daemon unreachable: no answer\n");
        CHECK(routing.ran_here.empty());
    }
    CHECK(routing.sent.empty());
}

TEST_CASE("A pipe override that names no pipe stops the commands that need the pipe") {
    Routing routing;
    routing.pipe = std::unexpected(Error{"DWSO_PIPE: not a pipe"});
    CHECK(routing.run(command::List{}) == 5);
    CHECK(routing.errors == "Error: daemon unreachable: DWSO_PIPE: not a pipe\n");
    CHECK(routing.ran_here.empty());
    CHECK(routing.run(command::ConfigShow{}) == 0);
    CHECK(routing.ran_here.size() == 1);
    CHECK(routing.probed == 0);
}

TEST_CASE("Each command stands for one request") {
    const std::vector<std::pair<Command, Request>> requests{
            {command::Add{.url = "http://host.test/f[1-2]",
                          .folder = "other",
                          .referrer = "http://from.test/",
                          .headers = {"X-A:  b:c ", "X-Empty:"},
                          .immediate = true,
                          .no_expand = true},
             request::Add{.url = "http://host.test/f[1-2]",
                          .folder = "other",
                          .referrer = "http://from.test/",
                          .headers = {{"X-A", "b:c"}, {"X-Empty", ""}},
                          .immediate = true,
                          .no_expand = true}},
            {command::List{.status = "pending, Error,", .folder = "other"},
             request::List{.statuses = {DownloadStatus::Pending, DownloadStatus::Error}, .folder = "other"}},
            {command::Status{.id = kId}, request::Get{kTask}},
            {command::Start{.id = kId, .wait = true}, request::Start{kTask}},
            {command::Pause{.id = kId}, request::Pause{kTask}},
            {command::Remove{.id = kId}, request::Remove{kTask}},
            {command::StartAll{.folder = "other"}, request::StartAll{"other"}},
            {command::PauseAll{}, request::PauseAll{}},
            {command::Wait{.id = kId, .timeout = 3}, request::Wait{.id = kTask, .timeout_secs = 3}},
            {command::Modify{.id = kId, .clear_referrer = true, .headers = {"X-A: 1"}, .remove_headers = {"X-B"}},
             request::Modify{
                     .id = kTask,
                     .edit = {.clear_referrer = true, .set_headers = {{"X-A", "1"}}, .remove_headers = {"X-B"}}}},
            {command::Priority{.id = kId, .set = 200}, request::Priority{.id = kTask, .priority = 200}},
            {command::Move{.id = kId, .to_top = true}, request::Move{.id = kTask, .op = move_op::ToTop{}}},
            {command::Move{.id = kId, .to_bottom = true}, request::Move{.id = kTask, .op = move_op::ToBottom{}}},
            {command::Move{.id = kId, .before = kId}, request::Move{.id = kTask, .op = move_op::Before{kTask}}},
            {command::Move{.id = kId, .folder = "other"}, request::Move{.id = kTask, .op = move_op::Folder{"other"}}},
            {command::ConfigSet{.key = "download.max_concurrent", .value = "5"},
             request::ConfigSet{.key = "download.max_concurrent", .value = "5"}},
            {command::ScriptEnable{.name = "a.js"}, request::SetScriptEnabled{.name = "a.js", .enabled = true}},
            {command::ScriptDisable{.name = "a.js"}, request::SetScriptEnabled{.name = "a.js", .enabled = false}},
            {command::ScriptReload{}, request::ReloadScripts{}},
            {command::DaemonPing{}, request::Ping{}},
            {command::DaemonStatus{}, request::Status{}},
            {command::DaemonStop{}, request::Shutdown{}},
    };
    for (const auto& [command, request] : requests) {
        INFO("command " << command.index());
        const auto made = requestFor(command);
        REQUIRE(made);
        CHECK(*made == request);
    }
}

TEST_CASE("An argument that is wrong is invalid input, and nothing is sent") {
    const std::vector<std::pair<Command, std::string>> wrong{
            {command::Status{.id = "nope"}, "Invalid UUID format"},
            {command::Add{.url = "u", .headers = {"no colon SECRET"}}, "invalid header: expected \"Name: value\""},
            {command::Add{.url = "u", .headers = {": SECRET"}}, "invalid header: empty name"},
            {command::Add{.url = "u", .headers = {"Bad Name: SECRET"}},
             "invalid header: name is not a valid HTTP header name"},
            {command::Modify{.id = kId, .headers = {"Cookie: SECRET\r\nX-Added: 1"}},
             "invalid header: value contains bytes not allowed in an HTTP header value"},
            {command::List{.status = "bogus"}, "unknown status 'bogus'"},
            {command::Move{.id = kId}, "Must specify one of: --to-top, --to-bottom, --before, --folder"},
            {command::Move{.id = kId, .before = "nope"}, "Invalid before UUID format"},
    };
    Routing routing;
    for (const auto& [command, message] : wrong) {
        CHECK(routing.run(command) == 3);
        CHECK(routing.errors == "Error: " + message + "\n");
    }
    CHECK(routing.sent.empty());
}

TEST_CASE("The reply of the daemon is written, with the exit code that it stands for") {
    Routing routing;
    const auto replies = [&routing](const Response& reply) {
        routing.answer = [reply](const Request&) -> Answer { return reply; };
    };

    replies(response::Added{.added = {{.id = kTask, .url = "http://host.test/a"}},
                            .skipped = {{.url = "nope", .reason = "invalid_url"}}});
    CHECK(routing.run(command::Add{.url = "http://host.test/a", .quiet = true}) == 0);
    CHECK(routing.output == std::string(kId) + "\n");
    CHECK(routing.errors == "Skipping invalid URL: nope\n");

    replies(response::Tasks{});
    CHECK(routing.run(command::List{.json = true}) == 0);
    CHECK(routing.output == "[]\n");

    replies(response::Task{.task = {.id = kTask, .headers = {{"Cookie", "sid=SECRET"}}}});
    CHECK(routing.run(command::Status{.id = kId, .json = true}) == 0);
    CHECK(routing.output.contains("<redacted>"));
    CHECK_FALSE(routing.output.contains("SECRET"));
    CHECK(routing.run(command::Status{.id = kId, .json = true, .show_secrets = true}) == 0);
    CHECK(routing.output.contains("sid=SECRET"));

    replies(response::Pong{.pid = 77});
    CHECK(routing.run(command::DaemonPing{}) == 0);
    CHECK(routing.output == "dwso daemon running (pid 77, protocol 1)\n");

    replies(response::Status{.status = {.pid = 77}});
    CHECK(routing.run(command::DaemonStatus{}) == 0);
    CHECK(routing.output.starts_with("pid: 77\n"));

    replies(response::Waited{.outcome = WaitOutcome::Timeout});
    CHECK(routing.run(command::Wait{.id = kId}) == 8);
    CHECK(routing.output == "Timed out waiting for download\n");

    replies(response::Error{.code = ErrorCode::NotFound, .message = "Download not found"});
    CHECK(routing.run(command::Pause{.id = kId}) == 2);
    CHECK(routing.errors == "Error: Download not found\n");

    replies(response::Ok{"done"});
    CHECK(routing.run(command::List{}) == 1);
    CHECK(routing.errors == "Error: unexpected reply: ok\n");

    routing.answer = [](const Request&) -> Answer {
        return std::unexpected(PipeError{.message = "control pipe closed before responding"});
    };
    CHECK(routing.run(command::Pause{.id = kId}) == 5);
    CHECK(routing.errors == "Error: control pipe closed before responding\n");
}

TEST_CASE("A reply is waited for 30 seconds, and that to a wait for its own time and 10 seconds") {
    Routing routing;
    routing.answer = [](const Request&) -> Answer { return response::Waited{}; };
    routing.run(command::Pause{.id = kId});
    routing.run(command::Wait{.id = kId, .timeout = 5});
    routing.run(command::Wait{.id = kId});
    routing.run(command::Wait{.id = kId, .timeout = UINT64_MAX});
    CHECK(routing.limits == std::vector<Limit>{30s, 15s, std::nullopt, std::nullopt});
}

TEST_CASE("start --wait beside a daemon starts the download and then waits for it without a limit") {
    Routing routing;
    routing.answer = [](const Request& request) -> Answer {
        if (std::holds_alternative<request::Start>(request)) return response::Ok{"Started download: a"};
        return response::Waited{.outcome = WaitOutcome::Failed};
    };
    CHECK(routing.run(command::Start{.id = kId, .wait = true}) == 6);
    CHECK(routing.sent == std::vector<Request>{request::Start{kTask}, request::Wait{.id = kTask}});
    CHECK(routing.limits.back() == std::nullopt);
    CHECK(routing.output == "Started download: a\nDownload failed\n");

    routing.sent.clear();
    routing.answer = [](const Request&) -> Answer {
        return response::Error{.code = ErrorCode::NotFound, .message = "Download not found"};
    };
    CHECK(routing.run(command::Start{.id = kId, .wait = true}) == 2);
    CHECK(routing.sent.size() == 1);
}

TEST_CASE("daemon stop is done when the name of the pipe is free") {
    Routing routing;
    // The daemon keeps the name while it saves, and gives no answer then.
    routing.probes = {kRunning, kRunning, kUnreachable, kNotRunning};
    CHECK(routing.run(command::DaemonStop{}) == 0);
    CHECK(routing.output == "dwso daemon stopped\n");
    CHECK(routing.sent == std::vector<Request>{request::Shutdown{}});
    CHECK(routing.probed == 4);
}

TEST_CASE("daemon stop gives up after 10 seconds with 8") {
    Routing routing;
    CHECK(routing.run(command::DaemonStop{}) == 8);
    CHECK(routing.errors == "Error: timed out waiting for the daemon to stop\n");
    CHECK(routing.time.time_since_epoch() == 10s);
}

TEST_CASE("daemon stop without a reply succeeds when the daemon is gone") {
    Routing routing;
    routing.answer = [](const Request&) -> Answer { return std::unexpected(PipeError{.message = "closed"}); };
    routing.probes = {kRunning, kNotRunning};
    CHECK(routing.run(command::DaemonStop{}) == 0);
    CHECK(routing.output == "dwso daemon stopped\n");

    routing.probes = {kRunning};
    CHECK(routing.run(command::DaemonStop{}) == 5);
    CHECK(routing.errors == "Error: closed\n");
}

TEST_CASE("Every command that can run in its own process has what runs it there") {
    for (const Command& command : everyCommand(std::make_index_sequence<std::variant_size_v<Command>>())) {
        const std::string_view name = std::visit([](const auto& body) { return body.kName; }, command);
        INFO(name);
        const bool never_here = routeOf(command) == Route::Daemon;
        CHECK((handlerOf(command) == Handler::None) == never_here);
    }
}

TEST_CASE("Without a daemon script reload runs where no engine is started") {
    CHECK(handlerOf(command::ScriptReload{}) == Handler::Scripts);
}

TEST_CASE("Without a daemon only a command that changes a file takes the writer lock") {
    const std::set<std::string_view> changing{"add",
                                              "batch-add",
                                              "pause",
                                              "remove",
                                              "pause-all",
                                              "modify",
                                              "priority",
                                              "move",
                                              "clear",
                                              "config set",
                                              "script enable",
                                              "script disable",
                                              "folder create",
                                              "folder config",
                                              "folder delete",
                                              "import queue",
                                              "import config",
                                              "test generate-tasks",
                                              "test reset-queue",
                                              "test reset-config"};
    Routing routing;
    routing.probes = {kNotRunning};
    const auto check = [&routing](const Command& command, bool takes) {
        routing.lock_asked = 0;
        routing.held_when_run = false;
        routing.run(command);
        CHECK(routing.lock_asked == (takes ? 1 : 0));
        CHECK(routing.held_when_run == takes);
        CHECK_FALSE(routing.held);
    };
    for (const Command& command : everyCommand(std::make_index_sequence<std::variant_size_v<Command>>())) {
        const std::string_view name = std::visit([](const auto& body) { return body.kName; }, command);
        INFO(name);
        check(command, changing.contains(name));
    }
    // What only a daemon can do is refused without one, so it changes nothing.
    INFO("start --wait and add --immediate");
    check(command::Start{.id = kId, .wait = true}, true);
    check(command::Add{.url = "http://host.test/a", .immediate = true}, false);
}

TEST_CASE("Beside a daemon no command takes the writer lock") {
    Routing routing;
    for (const Command& command :
         {Command(command::PauseAll{}), Command(command::Clear{.status = "error"}), Command(command::ConfigShow{})}) {
        routing.run(command);
        CHECK(routing.lock_asked == 0);
    }
}

TEST_CASE("A command waits for the writer lock for 10 seconds, and probes again when it has it") {
    Routing routing;
    routing.probes = {kNotRunning};
    CHECK(routing.run(command::PauseAll{}) == 0);
    CHECK(routing.lock_wait == 10s);
    CHECK(routing.probed == 2);
    CHECK(routing.ran_here == std::vector<std::string>{"pause-all"});
    CHECK(routing.held_when_run);
    CHECK_FALSE(routing.held);
}

TEST_CASE("A daemon that has started while a command waited for the writer lock gets the command, or refuses it") {
    // Whether the command got the lock or gave up.
    const bool got = GENERATE(true, false);
    Routing routing;
    routing.lock_free = got;

    routing.probes = {kNotRunning, kRunning};
    CHECK(routing.run(command::PauseAll{}) == 0);
    CHECK(routing.sent == std::vector<Request>{request::PauseAll{}});
    CHECK_FALSE(routing.held_when_sent);
    CHECK(routing.ran_here.empty());

    routing.probes = {kNotRunning, kRunning};
    CHECK(routing.run(command::Clear{.status = "error"}) == 4);
    CHECK(routing.errors ==
          "Error: dwso is running (pid 77) for this config directory; stop it first with `dwso daemon stop`\n");
    CHECK(routing.ran_here.empty());
}

TEST_CASE("A writer lock that another keeps gives 4, and nothing is run") {
    Routing routing;
    routing.probes = {kNotRunning};
    routing.lock_free = false;
    CHECK(routing.run(command::PauseAll{}) == 4);
    CHECK(routing.errors == "Error: another dwso is working on this config directory; try again when it has ended\n");
    CHECK(routing.ran_here.empty());
    CHECK(routing.sent.empty());
}

TEST_CASE("A name of the pipe that is taken without an answer after the wait gives 5") {
    Routing routing;
    routing.probes = {kNotRunning, kUnreachable};
    CHECK(routing.run(command::PauseAll{}) == 5);
    CHECK(routing.errors == "Error: daemon unreachable: no answer\n");
    CHECK(routing.ran_here.empty());
    CHECK_FALSE(routing.held);
}

TEST_CASE("A writer lock that cannot be taken gives 1") {
    Routing routing;
    routing.probes = {kNotRunning};
    routing.lock_error = Error{"access is denied"};
    CHECK(routing.run(command::PauseAll{}) == 1);
    CHECK(routing.errors == "Error: failed to lock the config directory: access is denied\n");
    CHECK(routing.ran_here.empty());
}

}  // namespace
}  // namespace dwso
