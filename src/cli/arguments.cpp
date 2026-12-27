#include "cli/arguments.h"

#include <argparse/argparse.hpp>

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "cli/error.h"
#include "engine/url.h"
#include "git_hash.h"
#include "model/header_rules.h"

namespace dwso {
namespace {

using argparse::ArgumentParser;

// The command of a parser that has parsed, or what is wrong with its values.
using Parsed = std::expected<Command, std::string>;
using Make = std::function<Parsed(const ArgumentParser&)>;

struct Node {
    Node(Node* parent_node, const std::string& node_name, std::string node_about)
        : parser(node_name, "", argparse::default_arguments::none),
          name(node_name),
          path(parent_node ? parent_node->path + " " + node_name : node_name),
          about(std::move(node_about)),
          parent(parent_node) {}

    ArgumentParser parser;
    std::string name;
    std::string path;  // as typed, from `dwso` on
    std::string about;
    Node* parent;
    std::vector<Node*> children{};
    Make make{};  // none for a command that only has subcommands
    bool is_help = false;
};

// Thrown out of the parsing by -h and -V, which end it whatever follows.
struct HelpWanted {
    const Node* node;
};
struct VersionWanted {};

bool isSet(const ArgumentParser& parser, std::string_view name) { return parser.get<bool>(name); }

// The value of a required argument.
std::string valueOf(const ArgumentParser& parser, std::string_view name) { return parser.get(name); }

std::optional<std::string> given(const ArgumentParser& parser, std::string_view name) { return parser.present(name); }

// The values of an argument that can be repeated.
std::vector<std::string> allOf(const ArgumentParser& parser, std::string_view name) {
    auto values = parser.present<std::vector<std::string>>(name);
    return values ? std::move(*values) : std::vector<std::string>{};
}

// Numbers are taken as text and converted here, so that one that does not fit is a usage error. A `+` may come first.
template <class T>
std::expected<T, std::string> number(std::string_view text, std::string_view name) {
    const std::string_view digits = text.starts_with('+') ? text.substr(1) : text;
    T value{};
    const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (error != std::errc{} || end != digits.data() + digits.size()) {
        return std::unexpected(std::format("invalid value '{}' for '{}': a whole number from 0 to {} is needed", text,
                                           name, std::numeric_limits<T>::max()));
    }
    return value;
}

// The parsers of all commands. They keep what they have parsed, so an object is used for one command line.
class CommandLine {
public:
    CommandLine();

    Node& root() { return nodes_.front(); }

private:
    Node& node(Node* parent, const std::string& name, const std::string& about);
    // A command that runs.
    Node& leaf(Node& parent, const std::string& name, const std::string& about, Make make);
    // A command with subcommands.
    Node& group(Node& parent, const std::string& name, const std::string& about);
    // `help [COMMAND]...`, which every command with subcommands has.
    void addHelp(Node& parent);

    void addDownloadCommands();
    void addSettingsCommands();
    void addOtherCommands();

    // Declared before the parsers, whose copies of its arguments keep views into it.
    ArgumentParser global_{"dwso", "", argparse::default_arguments::none};
    std::list<Node> nodes_;  // a list, because the parsers refer to each other
};

Node& CommandLine::node(Node* parent, const std::string& name, const std::string& about) {
    Node& added = nodes_.emplace_back(parent, name, about);
    if (parent) {
        added.parser.add_description(about);
        parent->children.push_back(&added);
        parent->parser.add_subparser(added.parser);
    }
    return added;
}

Node& CommandLine::leaf(Node& parent, const std::string& name, const std::string& about, Make make) {
    Node& added = node(&parent, name, about);
    added.make = std::move(make);
    return added;
}

Node& CommandLine::group(Node& parent, const std::string& name, const std::string& about) {
    Node& added = node(&parent, name, about);
    addHelp(added);
    return added;
}

void CommandLine::addHelp(Node& parent) {
    Node& help = node(&parent, "help", "Print the help of a command");
    help.is_help = true;
    help.parser.add_argument("command").metavar("COMMAND").nargs(argparse::nargs_pattern::any);
}

CommandLine::CommandLine() {
    global_.add_argument("--config").metavar("PATH").help("Override config directory path");
    global_.add_argument("--headless")
            .flag()
            .help("Run as a background daemon for this config directory. Only takes effect without a command");
    global_.add_argument("--tui").flag().help("Open the terminal interface (not available in this version yet)");
    global_.add_argument("-v", "--verbose").flag().help("Enable verbose logging (TRACE level)");

    Node& top = node(
            nullptr, "dwso",
            "Classic-style download manager. Without a subcommand it opens the window, which this version does not have yet; --tui opens the terminal interface, which it does not have yet either, and --headless runs the daemon.");
    addHelp(top);
    addDownloadCommands();
    addSettingsCommands();
    addOtherCommands();

    // After the arguments of each command, so that those come first in its help.
    for (Node& each : nodes_) {
        each.parser.add_parents(global_);
        each.parser.add_argument("-h", "--help").flag().help("Print help").action([&each](const std::string&) {
            throw HelpWanted{&each};
        });
    }
    top.parser.add_argument("-V", "--version").flag().help("Print version").action([](const std::string&) {
        throw VersionWanted{};
    });
}

void CommandLine::addDownloadCommands() {
    Node& top = root();

    auto& add = leaf(top, "add", "Add a new download", [](const ArgumentParser& p) -> Parsed {
                    return command::Add{.url = valueOf(p, "url"),
                                        .folder = given(p, "--folder"),
                                        .referrer = given(p, "--referrer"),
                                        .headers = allOf(p, "--header"),
                                        .immediate = isSet(p, "--immediate"),
                                        .quiet = isSet(p, "--quiet"),
                                        .json = isSet(p, "--json"),
                                        .no_expand = isSet(p, "--no-expand")};
                }).parser;
    add.add_argument("url").metavar("URL").help("URL to download");
    add.add_argument("--folder").metavar("FOLDER").help("Folder ID to assign; the \"default\" folder when omitted");
    add.add_argument("--referrer").metavar("REFERRER").help("Set the Referer header; wins over one given by --header");
    add.add_argument("--header").metavar("K:V").append().help("Add a header as \"Name: value\" (repeatable)");
    add.add_argument("--immediate").flag().help("Start the download right away (requires a running daemon)");
    auto& output = add.add_mutually_exclusive_group();
    output.add_argument("-q", "--quiet").flag().help("Print only the new task IDs, one per line");
    output.add_argument("--json").flag().help("Print the result as JSON");
    add.add_argument("--no-expand").flag().help("Treat [n-m] in URLs literally instead of expanding it");

    auto& list =
            leaf(top, "list", "List all downloads", [](const ArgumentParser& p) -> Parsed {
                return command::List{
                        .json = isSet(p, "--json"), .status = given(p, "--status"), .folder = given(p, "--folder")};
            }).parser;
    list.add_argument("--json").flag().help("Output as JSON");
    list.add_argument("--status")
            .metavar("STATUS")
            .help("Filter by status, comma-separated (pending,downloading,paused,completed,error,deleted)");
    list.add_argument("--folder").metavar("FOLDER").help("Filter by folder ID or display name");

    auto& start = leaf(top, "start", "Start a download", [](const ArgumentParser& p) -> Parsed {
                      return command::Start{.id = valueOf(p, "id"), .wait = isSet(p, "--wait")};
                  }).parser;
    start.add_argument("id").metavar("ID").help("Download ID (UUID)");
    start.add_argument("--wait").flag().help("Wait until the download ends; needed without a running daemon");

    auto& pause = leaf(top, "pause", "Pause a download", [](const ArgumentParser& p) -> Parsed {
                      return command::Pause{.id = valueOf(p, "id")};
                  }).parser;
    pause.add_argument("id").metavar("ID").help("Download ID (UUID)");

    auto& remove = leaf(top, "remove", "Remove a download", [](const ArgumentParser& p) -> Parsed {
                       return command::Remove{.id = valueOf(p, "id")};
                   }).parser;
    remove.add_argument("id").metavar("ID").help("Download ID (UUID)");

    auto& status =
            leaf(top, "status", "Show download status", [](const ArgumentParser& p) -> Parsed {
                return command::Status{
                        .id = valueOf(p, "id"), .json = isSet(p, "--json"), .show_secrets = isSet(p, "--show-secrets")};
            }).parser;
    status.add_argument("id").metavar("ID").help("Download ID (UUID)");
    status.add_argument("--json").flag().help("Output as JSON");
    status.add_argument("--show-secrets")
            .flag()
            .help("Show every header value, including credentials such as Authorization and Cookie");

    auto& start_all = leaf(top, "start-all", "Start all downloads (requires a running daemon)",
                           [](const ArgumentParser& p) -> Parsed {
                               return command::StartAll{.folder = given(p, "--folder")};
                           }).parser;
    start_all.add_argument("--folder").metavar("FOLDER").help("Filter by folder ID");

    auto& pause_all = leaf(top, "pause-all", "Pause all downloads", [](const ArgumentParser& p) -> Parsed {
                          return command::PauseAll{.folder = given(p, "--folder")};
                      }).parser;
    pause_all.add_argument("--folder").metavar("FOLDER").help("Filter by folder ID");

    auto& wait = leaf(top, "wait", "Wait for a download to end; the exit code tells how",
                      [](const ArgumentParser& p) -> Parsed {
                          command::Wait result{.id = valueOf(p, "id"), .json = isSet(p, "--json")};
                          if (const auto text = given(p, "--timeout")) {
                              const auto seconds = number<uint64_t>(*text, "--timeout");
                              if (!seconds) return std::unexpected(seconds.error());
                              result.timeout = *seconds;
                          }
                          return result;
                      }).parser;
    wait.add_epilog("Exit codes: 0 completed, 2 removed, 6 failed, 7 paused, 8 timed out.");
    wait.add_argument("id").metavar("ID").help("Download ID (UUID)");
    wait.add_argument("--timeout").metavar("SECONDS").help("Give up waiting after this many seconds");
    wait.add_argument("--json").flag().help("Print the result as JSON");

    auto& clear = leaf(top, "clear", "Clear downloads by status (not while a daemon is running)",
                       [](const ArgumentParser& p) -> Parsed {
                           return command::Clear{.status = valueOf(p, "--status"), .folder = given(p, "--folder")};
                       }).parser;
    clear.add_argument("--status")
            .metavar("STATUS")
            .required()
            .help("Comma-separated status list (completed,error,paused,pending)");
    clear.add_argument("--folder").metavar("FOLDER").help("Filter by folder ID");

    auto& batch_add = leaf(top, "batch-add", "Add downloads from a file (not while a daemon is running)",
                           [](const ArgumentParser& p) -> Parsed {
                               return command::BatchAdd{.file = valueOf(p, "file"),
                                                        .folder = given(p, "--folder"),
                                                        .no_expand = isSet(p, "--no-expand")};
                           }).parser;
    batch_add.add_argument("file").metavar("FILE").help("File containing URLs (one per line)");
    batch_add.add_argument("--folder").metavar("FOLDER").help("Folder ID to assign");
    batch_add.add_argument("--no-expand").flag().help("Treat [n-m] in URLs literally instead of expanding it");

    auto& modify =
            leaf(top, "modify", "Change a queued download's referrer/headers", [](const ArgumentParser& p) -> Parsed {
                command::Modify result{.id = valueOf(p, "id"),
                                       .referrer = given(p, "--referrer"),
                                       .clear_referrer = isSet(p, "--clear-referrer"),
                                       .headers = allOf(p, "--header"),
                                       .remove_headers = allOf(p, "--remove-header")};
                if (!result.referrer && !result.clear_referrer && result.headers.empty() &&
                    result.remove_headers.empty()) {
                    return std::unexpected(
                            "one of --referrer, --clear-referrer, --header and --remove-header is required");
                }
                return result;
            }).parser;
    modify.add_argument("id").metavar("ID").help("Download ID (UUID)");
    auto& referrer = modify.add_mutually_exclusive_group();
    referrer.add_argument("--referrer").metavar("REFERRER").help("Set the Referer header; wins over --header");
    referrer.add_argument("--clear-referrer").flag().help("Remove the Referer header");
    modify.add_argument("--header").metavar("K:V").append().help("Add or replace a header as \"Name: value\"");
    modify.add_argument("--remove-header").metavar("K").append().help("Remove a header by name; applied last");

    auto& priority = leaf(top, "priority", "Set download priority", [](const ArgumentParser& p) -> Parsed {
                         const auto set = number<uint8_t>(valueOf(p, "--set"), "--set");
                         if (!set) return std::unexpected(set.error());
                         return command::Priority{.id = valueOf(p, "id"), .set = *set};
                     }).parser;
    priority.add_argument("id").metavar("ID").help("Download ID (UUID)");
    priority.add_argument("--set").metavar("VALUE").required().help("Priority value (0-255, higher = more priority)");

    auto& move =
            leaf(top, "move", "Move download in queue or to another folder", [](const ArgumentParser& p) -> Parsed {
                return command::Move{.id = valueOf(p, "id"),
                                     .to_top = isSet(p, "--to-top"),
                                     .to_bottom = isSet(p, "--to-bottom"),
                                     .before = given(p, "--before"),
                                     .folder = given(p, "--folder")};
            }).parser;
    move.add_argument("id").metavar("ID").help("Download ID (UUID)");
    auto& place = move.add_mutually_exclusive_group();
    place.add_argument("--to-top").flag().help("Move to top of queue");
    place.add_argument("--to-bottom").flag().help("Move to bottom of queue");
    place.add_argument("--before").metavar("ID").help("Move before another download");
    place.add_argument("--folder").metavar("FOLDER").help("Move to different folder");
}

void CommandLine::addSettingsCommands() {
    Node& top = root();

    Node& config = group(top, "config", "Manage configuration");
    auto& get = leaf(config, "get", "Get a configuration value", [](const ArgumentParser& p) -> Parsed {
                    return command::ConfigGet{.key = valueOf(p, "key")};
                }).parser;
    get.add_argument("key").metavar("KEY").help("Configuration key (e.g., download.max_concurrent)");
    auto& set = leaf(config, "set", "Set a configuration value", [](const ArgumentParser& p) -> Parsed {
                    return command::ConfigSet{.key = valueOf(p, "key"), .value = valueOf(p, "value")};
                }).parser;
    set.add_argument("key").metavar("KEY").help("Configuration key (e.g., download.max_concurrent)");
    set.add_argument("value").metavar("VALUE").help("Configuration value");
    auto& show_all = leaf(config, "show", "Show all configuration", [](const ArgumentParser& p) -> Parsed {
                         return command::ConfigShow{.json = isSet(p, "--json")};
                     }).parser;
    show_all.add_argument("--json").flag().help("Output as JSON");

    Node& folder = group(top, "folder", "Manage folders");
    auto& list = leaf(folder, "list", "List all folders", [](const ArgumentParser& p) -> Parsed {
                     return command::FolderList{.json = isSet(p, "--json")};
                 }).parser;
    list.add_argument("--json").flag().help("Output as JSON");
    auto& create = leaf(folder, "create", "Create a new folder (not while a daemon is running)",
                        [](const ArgumentParser& p) -> Parsed {
                            return command::FolderCreate{.id = valueOf(p, "id"),
                                                         .path = valueOf(p, "--path"),
                                                         .auto_start = isSet(p, "--auto-start")};
                        }).parser;
    create.add_argument("id").metavar("ID").help("Folder ID");
    create.add_argument("--path").metavar("PATH").required().help("Save path for downloads");
    create.add_argument("--auto-start").flag().help("Auto-start downloads");
    auto& show = leaf(folder, "show", "Show folder settings", [](const ArgumentParser& p) -> Parsed {
                     return command::FolderShow{.id = valueOf(p, "id"), .json = isSet(p, "--json")};
                 }).parser;
    show.add_argument("id").metavar("ID").help("Folder ID");
    show.add_argument("--json").flag().help("Output as JSON");
    auto& change = leaf(folder, "config", "Update folder configuration (not while a daemon is running)",
                        [](const ArgumentParser& p) -> Parsed {
                            return command::FolderConfig{.id = valueOf(p, "id"), .set = valueOf(p, "--set")};
                        }).parser;
    change.add_argument("id").metavar("ID").help("Folder ID");
    change.add_argument("--set")
            .metavar("KEY=VALUE")
            .required()
            .help("Configuration key=value (e.g., max_concurrent=5)");
    auto& drop = leaf(folder, "delete", "Delete a folder and its downloads; files stay (not while a daemon is running)",
                      [](const ArgumentParser& p) -> Parsed {
                          return command::FolderDelete{.id = valueOf(p, "id")};
                      }).parser;
    drop.add_argument("id").metavar("ID").help("Folder ID");

    Node& exports = group(top, "export", "Export data");
    auto& export_queue = leaf(exports, "queue", "Export queue to file", [](const ArgumentParser& p) -> Parsed {
                             return command::ExportQueue{.output = valueOf(p, "--output")};
                         }).parser;
    export_queue.add_argument("--output").metavar("FILE").required().help("Output file path");
    auto& export_config =
            leaf(exports, "config", "Export configuration to file", [](const ArgumentParser& p) -> Parsed {
                return command::ExportConfig{.output = valueOf(p, "--output")};
            }).parser;
    export_config.add_argument("--output").metavar("FILE").required().help("Output file path");

    // Without a default value of argparse, which would also accept the option without a value.
    const std::string default_folder_help =
            "What to do with the current default folder: \"keep\" (the default) carries it into the new configuration; \"replace\" writes the new content as is";
    Node& imports = group(top, "import", "Import data");
    auto& import_queue = leaf(imports, "queue", "Import queue from file (not while a daemon is running)",
                              [](const ArgumentParser& p) -> Parsed {
                                  return command::ImportQueue{.input = valueOf(p, "--input")};
                              }).parser;
    import_queue.add_argument("--input").metavar("FILE").required().help("Input file path");
    auto& import_config =
            leaf(imports, "config", "Import configuration from file (not while a daemon is running)",
                 [](const ArgumentParser& p) -> Parsed {
                     return command::ImportConfig{.input = valueOf(p, "--input"),
                                                  .default_folder = given(p, "--default-folder").value_or("keep")};
                 }).parser;
    import_config.add_argument("--input").metavar("FILE").required().help("Input file path");
    import_config.add_argument("--default-folder").metavar("keep|replace").help(default_folder_help);

    Node& test = group(top, "test", "Test utilities (not while a daemon is running)");
    auto& generate =
            leaf(test, "generate-tasks", "Generate test download tasks", [](const ArgumentParser& p) -> Parsed {
                const auto count = number<uint64_t>(valueOf(p, "--count"), "--count");
                if (!count) return std::unexpected(count.error());
                return command::TestGenerateTasks{.count = *count, .folder = given(p, "--folder")};
            }).parser;
    generate.add_argument("--count").metavar("COUNT").required().help("Number of tasks to generate");
    generate.add_argument("--folder").metavar("FOLDER").help("Folder ID for generated tasks");
    leaf(test, "reset-queue", "Reset queue (delete all downloads)",
         [](const ArgumentParser&) -> Parsed { return command::TestResetQueue{}; });
    auto& reset_config =
            leaf(test, "reset-config", "Reset configuration to defaults", [](const ArgumentParser& p) -> Parsed {
                return command::TestResetConfig{.default_folder = given(p, "--default-folder").value_or("keep")};
            }).parser;
    reset_config.add_argument("--default-folder").metavar("keep|replace").help(default_folder_help);
}

void CommandLine::addOtherCommands() {
    Node& top = root();

    auto& logs = leaf(top, "logs", "Display application logs", [](const ArgumentParser& p) -> Parsed {
                     command::Logs result{.follow = isSet(p, "--follow"), .level = given(p, "--level")};
                     if (const auto text = given(p, "--lines")) {
                         const auto lines = number<uint64_t>(*text, "--lines");
                         if (!lines) return std::unexpected(lines.error());
                         result.lines = *lines;
                     }
                     return result;
                 }).parser;
    logs.add_argument("-f", "--follow").flag().help("Follow log output (tail -f mode)");
    logs.add_argument("--level").metavar("LEVEL").help("Filter by log level (error, warn, info, debug, trace)");
    logs.add_argument("-n", "--lines").metavar("LINES").help("Number of lines to show (default: 50)");

    auto& history =
            leaf(top, "history", "Show download completion history", [](const ArgumentParser& p) -> Parsed {
                return command::History{
                        .today = isSet(p, "--today"), .folder = given(p, "--folder"), .json = isSet(p, "--json")};
            }).parser;
    history.add_argument("--today").flag().help("Show only today's completions");
    history.add_argument("--folder").metavar("FOLDER").help("Filter by folder ID");
    history.add_argument("--json").flag().help("Output as JSON");

    auto& stats = leaf(top, "stats", "Show download statistics", [](const ArgumentParser& p) -> Parsed {
                      return command::Stats{.folder = given(p, "--folder"), .json = isSet(p, "--json")};
                  }).parser;
    stats.add_argument("--folder").metavar("FOLDER").help("Filter by folder ID");
    stats.add_argument("--json").flag().help("Output as JSON");

    Node& debug = group(top, "debug", "Debug and diagnostic commands");
    auto& state =
            leaf(debug, "manager-state", "Show download manager internal state", [](const ArgumentParser& p) -> Parsed {
                return command::DebugManagerState{.json = isSet(p, "--json")};
            }).parser;
    state.add_argument("--json").flag().help("Output as JSON");
    auto& slots =
            leaf(debug, "folder-slots", "Show active folder and slot states", [](const ArgumentParser& p) -> Parsed {
                return command::DebugFolderSlots{.json = isSet(p, "--json")};
            }).parser;
    slots.add_argument("--json").flag().help("Output as JSON");
    auto& task = leaf(debug, "task", "Show detailed task information", [](const ArgumentParser& p) -> Parsed {
                     return command::DebugTask{.id = valueOf(p, "id"), .json = isSet(p, "--json")};
                 }).parser;
    task.add_argument("id").metavar("ID").help("Download ID (UUID)");
    task.add_argument("--json").flag().help("Output as JSON");
    leaf(debug, "validate-config", "Validate configuration",
         [](const ArgumentParser&) -> Parsed { return command::DebugValidateConfig{}; });
    auto& check = leaf(debug, "check-queue", "Check queue integrity", [](const ArgumentParser& p) -> Parsed {
                      return command::DebugCheckQueue{.json = isSet(p, "--json")};
                  }).parser;
    check.add_argument("--json").flag().help("Output as JSON");

    Node& script = group(top, "script", "Manage scripts (not available in this version yet)");
    auto& script_list =
            leaf(script, "list", "List all scripts", [](const ArgumentParser& p) -> Parsed {
                return command::ScriptList{.enabled_only = isSet(p, "--enabled-only"), .json = isSet(p, "--json")};
            }).parser;
    script_list.add_argument("--enabled-only").flag().help("Show only enabled scripts");
    script_list.add_argument("--json").flag().help("Output as JSON");
    auto& enable = leaf(script, "enable", "Enable a script", [](const ArgumentParser& p) -> Parsed {
                       return command::ScriptEnable{.name = valueOf(p, "name")};
                   }).parser;
    enable.add_argument("name").metavar("NAME").help("Script filename");
    auto& disable = leaf(script, "disable", "Disable a script", [](const ArgumentParser& p) -> Parsed {
                        return command::ScriptDisable{.name = valueOf(p, "name")};
                    }).parser;
    disable.add_argument("name").metavar("NAME").help("Script filename");
    auto& script_test =
            leaf(script, "test", "Test a script (dry run)", [](const ArgumentParser& p) -> Parsed {
                return command::ScriptTest{
                        .name = valueOf(p, "name"), .event = valueOf(p, "--event"), .url = valueOf(p, "--url")};
            }).parser;
    script_test.add_argument("name").metavar("NAME").help("Script filename to test");
    script_test.add_argument("--event").metavar("EVENT").required().help("Event to trigger");
    script_test.add_argument("--url").metavar("URL").required().help("URL for test context");
    leaf(script, "reload", "Reload all scripts",
         [](const ArgumentParser&) -> Parsed { return command::ScriptReload{}; });

    Node& bridge = group(top, "bridge", "Manage the Chrome Native Messaging bridge");
    auto& install = leaf(bridge, "install", "Install the Native Messaging host manifest and registry entry",
                         [](const ArgumentParser& p) -> Parsed {
                             return command::BridgeInstall{.extension_ids = allOf(p, "--extension-id"),
                                                           .bridge_path = given(p, "--bridge-path")};
                         }).parser;
    install.add_argument("--extension-id")
            .metavar("ID")
            .required()
            .append()
            .help("Allowed Chrome extension ID (repeatable)");
    install.add_argument("--bridge-path").metavar("PATH").help("Path to dwso-bridge.exe; by default beside dwso.exe");
    leaf(bridge, "uninstall", "Remove the Native Messaging host manifest and registry entry",
         [](const ArgumentParser&) -> Parsed { return command::BridgeUninstall{}; });
    leaf(bridge, "status", "Show the currently installed bridge configuration",
         [](const ArgumentParser&) -> Parsed { return command::BridgeStatus{}; });

    Node& daemon = group(top, "daemon", "Control a running daemon for this config directory");
    leaf(daemon, "ping", "Check whether a daemon is running",
         [](const ArgumentParser&) -> Parsed { return command::DaemonPing{}; });
    auto& daemon_status = leaf(daemon, "status", "Show daemon status (pid, uptime, queue counts)",
                               [](const ArgumentParser& p) -> Parsed {
                                   return command::DaemonStatus{.json = isSet(p, "--json")};
                               }).parser;
    daemon_status.add_argument("--json").flag().help("Output as JSON");
    leaf(daemon, "stop", "Ask a running daemon to shut down",
         [](const ArgumentParser&) -> Parsed { return command::DaemonStop{}; });
}

// argparse names a parser after its parent alone, so that of `config set` would be shown without `dwso`.
std::string withFullPath(const Node& node, std::string text) {
    if (!node.parent || !node.parent->parent) return text;
    const std::string shown = std::format("Usage: {} {}", node.parent->name, node.name);
    if (const size_t at = text.find(shown); at != std::string::npos) {
        text.replace(at, shown.size(), "Usage: " + node.path);
    }
    return text;
}

ParseExit helpOf(const Node& node) {
    std::string text = withFullPath(node, node.parser.help().str());
    // The other commands have their description after the usage line.
    if (!node.parent) text = node.about + "\n\n" + text;
    if (!text.ends_with('\n')) text += '\n';
    return {.code = 0, .output = std::move(text)};
}

ParseExit usageError(const Node& node, std::string_view problem) {
    return {.code = exit_code::kUsage,
            .error = std::format("error: {}\n\n{}\n\nFor more information, try '--help'.\n", problem,
                                 withFullPath(node, node.parser.usage()))};
}

// The command that the parsing got to, also when it failed there.
const Node& reached(const Node& root) {
    const Node* node = &root;
    while (true) {
        const auto child = std::ranges::find_if(
                node->children, [node](const Node* each) { return node->parser.is_subcommand_used(each->name); });
        if (child == node->children.end()) return *node;
        node = *child;
    }
}

constexpr std::string_view kHidden = "<redacted>";

// `Name: <redacted>`, or nothing of the text when its start is no header name.
std::string loggedHeader(std::string_view header) {
    const size_t colon = header.find(':');
    if (colon == std::string_view::npos) return std::string(kHidden);
    const std::string_view name = header.substr(0, colon);
    if (!isHeaderName(name)) return std::string(kHidden);
    return std::format("{}: {}", name, kHidden);
}

// The fields of a command as `name=value`. What is not named here is not logged, so that a new field stays out of the
// log until it is known to hold no credential.
template <class T>
void appendFields(const T& command, std::string& line) {
    const auto add = [&line](std::string_view name, std::string_view value) {
        std::format_to(std::back_inserter(line), " {}={}", name, value);
    };
    const auto addGiven = [&add](std::string_view name, const std::optional<std::string>& value) {
        if (value) add(name, *value);
    };
    const auto addFlag = [&line](std::string_view name, bool set) {
        if (set) std::format_to(std::back_inserter(line), " {}", name);
    };
    const auto addId = [&add](std::string_view name, std::string_view value) {
        // A URL typed in the place of an id could hold a password.
        add(name, Uuid::parse(value) ? value : "<invalid id>");
    };
    // The `id` of a folder command is a key or a name of a folder.
    constexpr bool kOfFolder = std::is_same_v<T, command::FolderShow> || std::is_same_v<T, command::FolderCreate> ||
                               std::is_same_v<T, command::FolderConfig> || std::is_same_v<T, command::FolderDelete>;

    if constexpr (requires { command.id; }) {
        if constexpr (kOfFolder) {
            add("folder", command.id);
        } else {
            addId("id", command.id);
        }
    }
    if constexpr (requires { command.url; }) add("url", loggableUrl(command.url));
    if constexpr (requires { command.file; }) add("file", command.file);
    if constexpr (requires { command.name; }) add("name", command.name);
    if constexpr (requires { command.event; }) add("event", command.event);
    if constexpr (requires { command.key; }) add("key", std::string_view(command.key).substr(0, command.key.find('=')));
    if constexpr (requires { command.value; }) add("value", kHidden);
    if constexpr (requires { command.set; }) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(command.set)>, std::string>) {
            const size_t equals = command.set.find('=');
            add("set", equals == std::string::npos ? std::string(kHidden)
                                                   : std::format("{}={}", command.set.substr(0, equals), kHidden));
        } else {
            add("set", std::to_string(command.set));
        }
    }
    if constexpr (requires { command.folder; }) addGiven("folder", command.folder);
    if constexpr (requires { command.referrer; }) {
        if (command.referrer) add("referrer", kHidden);
    }
    if constexpr (requires { command.headers; }) {
        for (const std::string& header : command.headers) add("header", loggedHeader(header));
    }
    if constexpr (requires { command.remove_headers; }) {
        // A name alone, also when a value was typed behind it.
        for (const std::string& name : command.remove_headers) {
            add("remove-header", isHeaderName(name) ? std::string_view(name) : kHidden);
        }
    }
    if constexpr (requires { command.before; }) {
        if (command.before) addId("before", *command.before);
    }
    if constexpr (requires { command.status; }) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(command.status)>, std::string>) {
            add("status", command.status);
        } else {
            addGiven("status", command.status);
        }
    }
    if constexpr (requires { command.level; }) addGiven("level", command.level);
    if constexpr (requires { command.lines; }) {
        if (command.lines) add("lines", std::to_string(*command.lines));
    }
    if constexpr (requires { command.timeout; }) {
        if (command.timeout) add("timeout", std::to_string(*command.timeout));
    }
    if constexpr (requires { command.count; }) add("count", std::to_string(command.count));
    if constexpr (requires { command.path; }) add("path", command.path);
    if constexpr (requires { command.input; }) add("input", command.input);
    if constexpr (requires { command.output; }) add("output", command.output);
    if constexpr (requires { command.default_folder; }) add("default-folder", command.default_folder);
    if constexpr (requires { command.extension_ids; }) {
        for (const std::string& id : command.extension_ids) add("extension-id", id);
    }
    if constexpr (requires { command.bridge_path; }) addGiven("bridge-path", command.bridge_path);

    if constexpr (requires { command.immediate; }) addFlag("immediate", command.immediate);
    if constexpr (requires { command.quiet; }) addFlag("quiet", command.quiet);
    if constexpr (requires { command.json; }) addFlag("json", command.json);
    if constexpr (requires { command.no_expand; }) addFlag("no-expand", command.no_expand);
    if constexpr (requires { command.show_secrets; }) addFlag("show-secrets", command.show_secrets);
    if constexpr (requires { command.wait; }) addFlag("wait", command.wait);
    if constexpr (requires { command.clear_referrer; }) addFlag("clear-referrer", command.clear_referrer);
    if constexpr (requires { command.to_top; }) addFlag("to-top", command.to_top);
    if constexpr (requires { command.to_bottom; }) addFlag("to-bottom", command.to_bottom);
    if constexpr (requires { command.today; }) addFlag("today", command.today);
    if constexpr (requires { command.follow; }) addFlag("follow", command.follow);
    if constexpr (requires { command.enabled_only; }) addFlag("enabled-only", command.enabled_only);
    if constexpr (requires { command.auto_start; }) addFlag("auto-start", command.auto_start);
}

}  // namespace

std::string_view programVersion() { return DWSO_VERSION; }

std::string_view commandName(const Arguments& arguments) {
    if (arguments.command) {
        return std::visit([](const auto& command) { return command.kName; }, *arguments.command);
    }
    if (arguments.global.headless) return "headless";
    return arguments.global.tui ? "tui" : "window";
}

std::string loggedArguments(const Arguments& arguments) {
    std::string line(commandName(arguments));
    if (arguments.global.config) std::format_to(std::back_inserter(line), " config={}", *arguments.global.config);
    if (arguments.command) {
        std::visit([&line](const auto& command) { appendFields(command, line); }, *arguments.command);
    }
    return line;
}

std::expected<Arguments, ParseExit> parseArguments(std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(), "dwso");  // argparse takes the first for the program
    CommandLine line;
    try {
        line.root().parser.parse_args(arguments);
    } catch (const HelpWanted& wanted) {
        return std::unexpected(helpOf(*wanted.node));
    } catch (const VersionWanted&) {
        return std::unexpected(
                ParseExit{.code = 0, .output = std::format("dwso {} ({})\n", DWSO_VERSION, DWSO_GIT_HASH)});
    } catch (const std::exception& error) {
        std::string problem = error.what();
        // What follows `=` in an unknown option can be a credential, as in a misspelt `--header=...`.
        if (problem.starts_with("Unknown argument: ")) problem = problem.substr(0, problem.find('='));
        return std::unexpected(usageError(reached(line.root()), problem));
    }

    const Node& last = reached(line.root());
    std::vector<const Node*> chain;
    for (const Node* node = &last; node; node = node->parent) chain.insert(chain.begin(), node);

    // Each command of the chain has its own copy of the global options. The innermost --config wins.
    Arguments result;
    for (const Node* node : chain) {
        if (auto config = given(node->parser, "--config")) {
            if (config->empty()) {
                return std::unexpected(
                        usageError(last, "invalid value '' for '--config <PATH>': the path must not be empty"));
            }
            result.global.config = std::move(config);
        }
        result.global.verbose = result.global.verbose || isSet(node->parser, "--verbose");
        result.global.headless = result.global.headless || isSet(node->parser, "--headless");
        result.global.tui = result.global.tui || isSet(node->parser, "--tui");
    }
    if (result.global.tui && result.global.headless) {
        return std::unexpected(usageError(last, "the argument '--tui' cannot be used with '--headless'"));
    }

    if (last.is_help) {
        const Node* target = last.parent;
        for (const std::string& name : allOf(last.parser, "command")) {
            const auto child = std::ranges::find(target->children, name, &Node::name);
            if (child == target->children.end()) {
                return std::unexpected(usageError(last, std::format("unrecognized subcommand '{}'", name)));
            }
            target = *child;
        }
        return std::unexpected(helpOf(*target));
    }
    if (last.make) {
        Parsed made = last.make(last.parser);
        if (!made) return std::unexpected(usageError(last, made.error()));
        result.command = std::move(*made);
    } else if (last.parent) {
        return std::unexpected(usageError(last, std::format("'{}' requires a subcommand", last.path)));
    }
    return result;
}

}  // namespace dwso
