#ifndef DWSO_CLI_ARGUMENTS_H_
#define DWSO_CLI_ARGUMENTS_H_

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// The command line of dwso.

namespace dwso {

// The options that are accepted before and after the command.
struct GlobalOptions {
    std::optional<std::string> config = std::nullopt;  // never empty
    bool verbose = false;
    bool headless = false;
    bool tui = false;
};

// One struct for each command. Ids, headers, statuses, levels and the choice of --default-folder are kept as typed: a
// wrong one is invalid input, which the command reports, and not a usage error.
namespace command {

struct Add {
    static constexpr std::string_view kName = "add";
    std::string url{};
    std::optional<std::string> folder = std::nullopt;
    std::optional<std::string> referrer = std::nullopt;
    std::vector<std::string> headers{};
    bool immediate = false;
    bool quiet = false;
    bool json = false;
    bool no_expand = false;
};
struct BatchAdd {
    static constexpr std::string_view kName = "batch-add";
    std::string file{};
    std::optional<std::string> folder = std::nullopt;
    bool no_expand = false;
};
struct List {
    static constexpr std::string_view kName = "list";
    bool json = false;
    std::optional<std::string> status = std::nullopt;
    std::optional<std::string> folder = std::nullopt;
};
struct Status {
    static constexpr std::string_view kName = "status";
    std::string id{};
    bool json = false;
    bool show_secrets = false;
};
struct Start {
    static constexpr std::string_view kName = "start";
    std::string id{};
    bool wait = false;
};
struct Pause {
    static constexpr std::string_view kName = "pause";
    std::string id{};
};
struct Remove {
    static constexpr std::string_view kName = "remove";
    std::string id{};
};
struct StartAll {
    static constexpr std::string_view kName = "start-all";
    std::optional<std::string> folder = std::nullopt;
};
struct PauseAll {
    static constexpr std::string_view kName = "pause-all";
    std::optional<std::string> folder = std::nullopt;
};
struct Wait {
    static constexpr std::string_view kName = "wait";
    std::string id{};
    std::optional<uint64_t> timeout = std::nullopt;  // seconds
    bool json = false;
};
struct Modify {
    static constexpr std::string_view kName = "modify";
    std::string id{};
    std::optional<std::string> referrer = std::nullopt;
    bool clear_referrer = false;
    std::vector<std::string> headers{};
    std::vector<std::string> remove_headers{};
};
struct Priority {
    static constexpr std::string_view kName = "priority";
    std::string id{};
    uint8_t set = 0;
};
// At most one of the four places is given. A move without one is invalid input.
struct Move {
    static constexpr std::string_view kName = "move";
    std::string id{};
    bool to_top = false;
    bool to_bottom = false;
    std::optional<std::string> before = std::nullopt;
    std::optional<std::string> folder = std::nullopt;
};
struct Clear {
    static constexpr std::string_view kName = "clear";
    std::string status{};
    std::optional<std::string> folder = std::nullopt;
};
struct ConfigGet {
    static constexpr std::string_view kName = "config get";
    std::string key{};
};
struct ConfigSet {
    static constexpr std::string_view kName = "config set";
    std::string key{};
    std::string value{};
};
struct ConfigShow {
    static constexpr std::string_view kName = "config show";
    bool json = false;
};
struct FolderList {
    static constexpr std::string_view kName = "folder list";
    bool json = false;
};
struct FolderShow {
    static constexpr std::string_view kName = "folder show";
    std::string id{};
    bool json = false;
};
struct FolderCreate {
    static constexpr std::string_view kName = "folder create";
    std::string id{};
    std::string path{};
    bool auto_start = false;
};
struct FolderConfig {
    static constexpr std::string_view kName = "folder config";
    std::string id{};
    std::string set{};  // key=value
};
struct FolderDelete {
    static constexpr std::string_view kName = "folder delete";
    std::string id{};
};
struct ExportQueue {
    static constexpr std::string_view kName = "export queue";
    std::string output{};
};
struct ExportConfig {
    static constexpr std::string_view kName = "export config";
    std::string output{};
};
struct ImportQueue {
    static constexpr std::string_view kName = "import queue";
    std::string input{};
};
struct ImportConfig {
    static constexpr std::string_view kName = "import config";
    std::string input{};
    std::string default_folder{};  // `keep` when not given
};
struct Logs {
    static constexpr std::string_view kName = "logs";
    bool follow = false;
    std::optional<std::string> level = std::nullopt;
    std::optional<uint64_t> lines = std::nullopt;
};
struct History {
    static constexpr std::string_view kName = "history";
    bool today = false;
    std::optional<std::string> folder = std::nullopt;
    bool json = false;
};
struct Stats {
    static constexpr std::string_view kName = "stats";
    std::optional<std::string> folder = std::nullopt;
    bool json = false;
};
struct DebugManagerState {
    static constexpr std::string_view kName = "debug manager-state";
    bool json = false;
};
struct DebugFolderSlots {
    static constexpr std::string_view kName = "debug folder-slots";
    bool json = false;
};
struct DebugTask {
    static constexpr std::string_view kName = "debug task";
    std::string id{};
    bool json = false;
};
struct DebugValidateConfig {
    static constexpr std::string_view kName = "debug validate-config";
};
struct DebugCheckQueue {
    static constexpr std::string_view kName = "debug check-queue";
    bool json = false;
};
struct TestGenerateTasks {
    static constexpr std::string_view kName = "test generate-tasks";
    uint64_t count = 0;
    std::optional<std::string> folder = std::nullopt;
};
struct TestResetQueue {
    static constexpr std::string_view kName = "test reset-queue";
};
struct TestResetConfig {
    static constexpr std::string_view kName = "test reset-config";
    std::string default_folder{};  // `keep` when not given
};
struct BridgeInstall {
    static constexpr std::string_view kName = "bridge install";
    std::vector<std::string> extension_ids{};
    std::optional<std::string> bridge_path = std::nullopt;
};
struct BridgeUninstall {
    static constexpr std::string_view kName = "bridge uninstall";
};
struct BridgeStatus {
    static constexpr std::string_view kName = "bridge status";
};
struct DaemonPing {
    static constexpr std::string_view kName = "daemon ping";
};
struct DaemonStatus {
    static constexpr std::string_view kName = "daemon status";
    bool json = false;
};
struct DaemonStop {
    static constexpr std::string_view kName = "daemon stop";
};
struct ScriptList {
    static constexpr std::string_view kName = "script list";
    bool enabled_only = false;
    bool json = false;
};
struct ScriptEnable {
    static constexpr std::string_view kName = "script enable";
    std::string name{};
};
struct ScriptDisable {
    static constexpr std::string_view kName = "script disable";
    std::string name{};
};
struct ScriptTest {
    static constexpr std::string_view kName = "script test";
    std::string name{};
    std::string event{};
    std::string url{};
};
struct ScriptReload {
    static constexpr std::string_view kName = "script reload";
};

}  // namespace command

using Command = std::variant<
        command::Add, command::BatchAdd, command::List, command::Status, command::Start, command::Pause,
        command::Remove, command::StartAll, command::PauseAll, command::Wait, command::Modify, command::Priority,
        command::Move, command::Clear, command::ConfigGet, command::ConfigSet, command::ConfigShow, command::FolderList,
        command::FolderShow, command::FolderCreate, command::FolderConfig, command::FolderDelete, command::ExportQueue,
        command::ExportConfig, command::ImportQueue, command::ImportConfig, command::Logs, command::History,
        command::Stats, command::DebugManagerState, command::DebugFolderSlots, command::DebugTask,
        command::DebugValidateConfig, command::DebugCheckQueue, command::TestGenerateTasks, command::TestResetQueue,
        command::TestResetConfig, command::BridgeInstall, command::BridgeUninstall, command::BridgeStatus,
        command::DaemonPing, command::DaemonStatus, command::DaemonStop, command::ScriptList, command::ScriptEnable,
        command::ScriptDisable, command::ScriptTest, command::ScriptReload>;

struct Arguments {
    GlobalOptions global{};
    std::optional<Command> command = std::nullopt;
};

// Why there is nothing to run: help or the version were asked for (code 0, `output`), or the command line is wrong
// (code 2, `error`). Both texts end with a line feed.
struct ParseExit {
    int code = 0;
    std::string output{};
    std::string error{};
};

// `arguments` are those after the program name. Prints nothing and never exits.
std::expected<Arguments, ParseExit> parseArguments(std::vector<std::string> arguments);

// The number of this program, as the daemon reports it.
std::string_view programVersion();
// The number and the commit, as `--version` prints them after the name.
std::string versionWithCommit();

// The words of the command, such as `config set`. Without one: `headless`, `tui` or `window`.
std::string_view commandName(const Arguments& arguments);

// The command line for the log, without what can be a credential: the values of headers, of --referrer, of
// `config set` and of `folder config`, all but scheme, host, port and path of a URL, and a text in the place of an id
// that is none.
std::string loggedArguments(const Arguments& arguments);

}  // namespace dwso

#endif  // DWSO_CLI_ARGUMENTS_H_
