#ifndef DWSO_CLI_ARGUMENTS_H_
#define DWSO_CLI_ARGUMENTS_H_

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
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
    std::string file{};
    std::optional<std::string> folder = std::nullopt;
    bool no_expand = false;
};
struct List {
    bool json = false;
    std::optional<std::string> status = std::nullopt;
    std::optional<std::string> folder = std::nullopt;
};
struct Status {
    std::string id{};
    bool json = false;
    bool show_secrets = false;
};
struct Start {
    std::string id{};
    bool wait = false;
};
struct Pause {
    std::string id{};
};
struct Remove {
    std::string id{};
};
struct StartAll {
    std::optional<std::string> folder = std::nullopt;
};
struct PauseAll {
    std::optional<std::string> folder = std::nullopt;
};
struct Wait {
    std::string id{};
    std::optional<uint64_t> timeout = std::nullopt;  // seconds
    bool json = false;
};
struct Modify {
    std::string id{};
    std::optional<std::string> referrer = std::nullopt;
    bool clear_referrer = false;
    std::vector<std::string> headers{};
    std::vector<std::string> remove_headers{};
};
struct Priority {
    std::string id{};
    uint8_t set = 0;
};
// At most one of the four places is given. A move without one is invalid input.
struct Move {
    std::string id{};
    bool to_top = false;
    bool to_bottom = false;
    std::optional<std::string> before = std::nullopt;
    std::optional<std::string> folder = std::nullopt;
};
struct Clear {
    std::string status{};
    std::optional<std::string> folder = std::nullopt;
};
struct ConfigGet {
    std::string key{};
};
struct ConfigSet {
    std::string key{};
    std::string value{};
};
struct ConfigShow {
    bool json = false;
};
struct FolderList {
    bool json = false;
};
struct FolderShow {
    std::string id{};
    bool json = false;
};
struct FolderCreate {
    std::string id{};
    std::string path{};
    bool auto_start = false;
};
struct FolderConfig {
    std::string id{};
    std::string set{};  // key=value
};
struct FolderDelete {
    std::string id{};
};
struct ExportQueue {
    std::string output{};
};
struct ExportConfig {
    std::string output{};
};
struct ImportQueue {
    std::string input{};
};
struct ImportConfig {
    std::string input{};
    std::string default_folder{};  // `keep` when not given
};
struct Logs {
    bool follow = false;
    std::optional<std::string> level = std::nullopt;
    std::optional<uint64_t> lines = std::nullopt;
};
struct History {
    bool today = false;
    std::optional<std::string> folder = std::nullopt;
    bool json = false;
};
struct Stats {
    std::optional<std::string> folder = std::nullopt;
    bool json = false;
};
struct DebugManagerState {
    bool json = false;
};
struct DebugFolderSlots {
    bool json = false;
};
struct DebugTask {
    std::string id{};
    bool json = false;
};
struct DebugValidateConfig {};
struct DebugCheckQueue {
    bool json = false;
};
struct TestGenerateTasks {
    uint64_t count = 0;
    std::optional<std::string> folder = std::nullopt;
};
struct TestResetQueue {};
struct TestResetConfig {
    std::string default_folder{};  // `keep` when not given
};
struct BridgeInstall {
    std::vector<std::string> extension_ids{};
    std::optional<std::string> bridge_path = std::nullopt;
};
struct BridgeUninstall {};
struct BridgeStatus {};
struct DaemonPing {};
struct DaemonStatus {
    bool json = false;
};
struct DaemonStop {};
struct ScriptList {
    bool enabled_only = false;
    bool json = false;
};
struct ScriptEnable {
    std::string name{};
};
struct ScriptDisable {
    std::string name{};
};
struct ScriptTest {
    std::string name{};
    std::string event{};
    std::string url{};
};
struct ScriptReload {};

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

}  // namespace dwso

#endif  // DWSO_CLI_ARGUMENTS_H_
