#include "cli/file_commands.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "base/lowercase.h"
#include "base/paths.h"
#include "base/time.h"
#include "base/utf.h"
#include "base/uuid.h"
#include "cli/error.h"
#include "cli/report.h"
#include "cli/report_json.h"
#include "engine/queue.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/config_keys.h"
#include "model/naming.h"
#include "model/queue_file.h"
#include "model/settings.h"
#include "model/task.h"
#include "model/task_edit.h"
#include "model/text.h"
#include "script/files.h"

namespace dwso {
namespace {

// A refused command says why, and has changed nothing.
using Done = std::expected<void, CliError>;

std::unexpected<CliError> refused(std::string message, int code = exit_code::kError) {
    return std::unexpected(CliError{.code = code, .message = std::move(message)});
}

std::unexpected<CliError> invalidInput(std::string message) {
    return refused(std::move(message), exit_code::kInvalidInput);
}

std::unexpected<CliError> notFound(std::string message) { return refused(std::move(message), exit_code::kNotFound); }

// config.toml and queue.json as a command finds them.
struct Loaded {
    explicit Loaded(const FileContext& context)
        : config_file(context.config_dir.configFile(), context.default_directory),
          queue_file(context.config_dir.queueFile()),
          config(config_file.load()) {
        if (auto read = queue_file.load()) {
            tasks = std::move(*read);
        } else {
            queue_error = read.error().message;
        }
    }

    // For a command that changes the configuration only.
    Done configWritable() const {
        if (config_file.error()) return refused("config.toml must be fixed first; nothing was changed");
        return {};
    }

    Done writable() const {
        if (auto config_only = configWritable(); !config_only) return config_only;
        if (queue_error) return refused("queue.json must be fixed first; nothing was changed");
        return {};
    }

    Done saveQueue(const std::vector<DownloadTask>& records) {
        if (const auto saved = queue_file.save(records); !saved) {
            return refused("failed to save the queue: " + saved.error().message);
        }
        return {};
    }

    // With `whole`, the configuration does not come from the file, which is replaced even when it did not load.
    Done saveConfig(const Config& next, bool whole = false) {
        if (const std::vector<std::string> problems = validateConfig(next); !problems.empty()) {
            std::string message;
            for (const std::string& problem : problems) {
                if (!message.empty()) message += ", ";
                message += problem;
            }
            return invalidInput(std::move(message));
        }
        if (const auto saved = whole ? config_file.replace(next) : config_file.save(next); !saved) {
            return refused("failed to save config: " + saved.error().message);
        }
        return {};
    }

    ConfigFile config_file;
    QueueFile queue_file;
    Config config;
    std::vector<DownloadTask> tasks{};
    std::optional<std::string> queue_error{};
};

Loaded load(const FileContext& context, CommandResult& result) {
    Loaded files(context);
    result.warnings = loadWarningText(files.config_file.error(), files.queue_error);
    return files;
}

bool isThere(const std::filesystem::path& path) { return isDirectory(path) || fileSize(path).has_value(); }

std::expected<std::string, CliError> readInput(const std::string& path) {
    auto bytes = readFile(pathFromText(path));
    if (!bytes) {
        return refused(bytes.error().not_found ? "File not found: " + path
                                               : std::format("failed to read {}: {}", path, bytes.error().message));
    }
    if (!isUtf8(*bytes)) return refused(std::format("failed to read {}: stream did not contain valid UTF-8", path));
    return std::move(*bytes);
}

Done writeExport(const std::string& path, std::string_view data) {
    if (const auto written = writeAtomic(pathFromText(path), data); !written) {
        return refused(std::format("failed to write {}: {}", path, written.error().message));
    }
    return {};
}

// ----- configuration -----

Done run(const command::ConfigGet& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    const auto value = getConfigValue(files.config, command.key);
    if (!value) return invalidInput(value.error().message);
    result.output = *value + "\n";
    return {};
}

Done run(const command::ConfigShow& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    if (command.json) {
        result.output = configJson(files.config);
        return {};
    }
    auto text = configText(files.config);
    if (!text) return refused("encode config: " + text.error().message);
    result.output = std::move(*text);
    return {};
}

// ----- folders -----

Done run(const command::FolderList& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    result.output = command.json ? folderListJson(files.config) : folderListText(files.config);
    return {};
}

std::unexpected<CliError> noFolder(std::string_view given) {
    return notFound(std::format("Folder '{}' not found", given));
}

Done run(const command::FolderShow& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    const auto id = resolveFolderId(files.config, command.id);
    if (!id) return noFolder(command.id);
    const Folder& folder = files.config.folders.at(*id);
    result.output = command.json ? folderJson(*id, folder) : folderShowText(folder);
    return {};
}

Done run(const command::FolderCreate& command, const FileContext& context, CommandResult& result) {
    // A relative path would mean another directory for a daemon that was started somewhere else.
    const auto path = cleanAbsolutePath(pathFromText(command.path));
    if (!path)
        return invalidInput(std::format("invalid path {}: {}", dwso::quoted(command.path), path.error().message));

    Loaded files = load(context, result);
    if (auto writable = files.configWritable(); !writable) return writable;
    const auto named = [&command](const auto& entry) { return entry.second.name == command.id; };
    if (std::ranges::any_of(files.config.folders, named)) {
        return invalidInput(std::format("Folder '{}' already exists", command.id));
    }
    const std::string save_path = pathText(*path);
    if (const auto made = createDirectories(*path); !made) {
        return refused(std::format("failed to create {}: {}", save_path, made.error().message));
    }
    Config next = files.config;
    next.folders.emplace(
            Uuid::random().text(),
            Folder{.name = command.id, .save_path = save_path, .auto_start_downloads = command.auto_start});
    if (auto saved = files.saveConfig(next); !saved) return saved;
    result.output = folderCreatedText(command.id, save_path, command.auto_start);
    return {};
}

Done run(const command::FolderConfig& command, const FileContext& context, CommandResult& result) {
    // Split at the first '=' only, so that a value such as a user agent can have one.
    const size_t equals = command.set.find('=');
    if (equals == std::string::npos) return invalidInput("Invalid format. Expected: key=value");
    const std::string_view key = trimWhiteSpace(std::string_view(command.set).substr(0, equals));
    const std::string_view value = trimWhiteSpace(std::string_view(command.set).substr(equals + 1));

    Loaded files = load(context, result);
    if (auto writable = files.configWritable(); !writable) return writable;
    const auto id = resolveFolderId(files.config, command.id);
    if (!id) return noFolder(command.id);
    Config next = files.config;
    if (const auto set = setFolderValue(next.folders.at(*id), key, value); !set) {
        return invalidInput(set.error().message);
    }
    if (auto saved = files.saveConfig(next); !saved) return saved;
    result.output = folderChangedText(key, value);
    return {};
}

Done run(const command::FolderDelete& command, const FileContext& context, CommandResult& result) {
    Loaded files = load(context, result);
    // Both files, because the downloads of the folder go with it.
    if (auto writable = files.writable(); !writable) return writable;
    const auto id = resolveFolderId(files.config, command.id);
    if (!id) return noFolder(command.id);
    const std::string name = files.config.folders.at(*id).name;
    // The next load would make a new default folder under another key and leave these downloads without one.
    if (name == kDefaultFolderName) return invalidInput("Cannot delete the default folder");

    // The downloads go first: when the configuration cannot be saved then, the folder stays and is empty. The other
    // order could leave downloads that no list shows.
    const size_t removed =
            std::erase_if(files.tasks, [&id](const DownloadTask& task) { return task.folder_id == *id; });
    if (removed > 0) {
        if (auto saved = files.saveQueue(files.tasks); !saved) return saved;
    }
    Config next = files.config;
    next.folders.erase(*id);
    if (auto saved = files.saveConfig(next); !saved) return saved;
    result.output = folderDeletedText(name, removed);
    return {};
}

// ----- queue -----

Done run(const command::Clear& command, const FileContext& context, CommandResult& result) {
    constexpr std::array<std::pair<std::string_view, DownloadStatus>, 4> kClearable{{
            {"completed", DownloadStatus::Completed},
            {"error", DownloadStatus::Error},
            {"paused", DownloadStatus::Paused},
            {"pending", DownloadStatus::Pending},
    }};
    constexpr std::string_view kValid = "completed, error, paused, pending";
    std::vector<DownloadStatus> wanted;
    for (const auto part : std::views::split(command.status, ',')) {
        const std::string_view name = trimWhiteSpace(std::string_view(part));
        if (name.empty()) continue;
        const auto found = std::ranges::find(kClearable, name, [](const auto& status) { return status.first; });
        if (found == kClearable.end()) {
            return invalidInput(std::format("Unknown status '{}'. Valid: {}", name, kValid));
        }
        wanted.push_back(found->second);
    }
    if (wanted.empty()) return invalidInput(std::format("No status specified. Valid: {}", kValid));

    Loaded files = load(context, result);
    if (auto writable = files.writable(); !writable) return writable;
    std::optional<std::string> folder;
    if (command.folder) {
        folder = resolveFolderId(files.config, *command.folder);
        if (!folder) return invalidInput("unknown folder");
    }
    const size_t removed = std::erase_if(files.tasks, [&](const DownloadTask& task) {
        // Nothing runs while this command may, so a download that the file has as running was interrupted, and `list`
        // shows it as paused.
        const DownloadStatus status = task.status == DownloadStatus::Downloading ? DownloadStatus::Paused : task.status;
        return (!folder || task.folder_id == *folder) && std::ranges::contains(wanted, status);
    });
    if (removed > 0) {
        if (auto saved = files.saveQueue(files.tasks); !saved) return saved;
    }
    result.output = clearedText(removed);
    return {};
}

// ----- export and import -----

Done run(const command::ExportQueue& command, const FileContext& context, CommandResult& result) {
    Loaded files = load(context, result);
    // The queue in memory is empty then, and its export would look like a backup of nothing.
    if (files.queue_error) return refused("queue.json did not load; nothing to export");
    for (DownloadTask& task : files.tasks) {
        if (task.status == DownloadStatus::Downloading) task.status = DownloadStatus::Paused;
    }
    if (auto written = writeExport(command.output, encodeQueue(files.tasks)); !written) return written;
    result.output = exportedQueueText(files.tasks.size(), command.output);
    return {};
}

Done run(const command::ExportConfig& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    if (files.config_file.error()) return refused("config.toml did not load; nothing to export");
    const auto text = encodeConfig(files.config);
    if (!text) return refused("encode config: " + text.error().message);
    if (auto written = writeExport(command.output, *text); !written) return written;
    result.output = exportedConfigText(command.output);
    return {};
}

// The whole file is checked before anything is added.
Done checkImported(const std::vector<DownloadTask>& tasks) {
    std::set<Uuid> seen;
    for (size_t i = 0; i < tasks.size(); ++i) {
        const DownloadTask& task = tasks[i];
        if (task.id == Uuid{}) return invalidInput(std::format("task {} has no id", i + 1));
        if (!seen.insert(task.id).second) {
            return invalidInput(std::format("task {} repeats id {}", i + 1, task.id.text()));
        }
        if (task.url.empty()) return invalidInput(std::format("task {} has an empty url", task.id.text()));
    }
    return {};
}

// The directory of the download and its name, as NTFS tells them apart.
struct Place {
    std::filesystem::path directory;
    std::string name;

    bool holds(const Place& other) const { return name == other.name && samePath(directory, other.directory); }
};

Place placeOf(const DownloadTask& task, const Config& config) {
    return {.directory = pathFromText(toLowercase(pathText(saveDirectory(config, task)))),
            .name = toLowercase(task.filename)};
}

// The part of an imported download can be another file of that name, which continuing would damage. It is kept only
// when the file has exactly the bytes of the record and no other record has taken the name. `others` are the settled
// records of the queue and of the import.
bool keepsPart(const DownloadTask& task, const Config& config, const std::vector<const DownloadTask*>& others) {
    if (task.downloaded == 0) return false;
    if (fileSize(saveDirectory(config, task) / pathFromText(task.filename)) != task.downloaded) return false;
    const Place place = placeOf(task, config);
    return std::ranges::none_of(others, [&](const DownloadTask* other) {
        return other->id != task.id && place.holds(placeOf(*other, config));
    });
}

Done run(const command::ImportQueue& command, const FileContext& context, CommandResult& result) {
    const auto data = readInput(command.input);
    if (!data) return std::unexpected(data.error());
    auto tasks = decodeQueue(*data, command.input);
    if (!tasks) return invalidInput(tasks.error().message);
    if (auto checked = checkImported(*tasks); !checked) return checked;

    Loaded files = load(context, result);
    if (auto writable = files.writable(); !writable) return writable;
    Queue queue(std::move(files.tasks));
    std::vector<DownloadTask> incoming;
    size_t existing = 0;
    size_t orphaned = 0;
    for (DownloadTask& task : *tasks) {
        if (queue.find(task.id)) {
            ++existing;
            continue;
        }
        // Nothing runs in this process, so the stored status is stale.
        if (task.status == DownloadStatus::Downloading) task.status = DownloadStatus::Paused;
        // The name of a file from elsewhere must not lead out of its directory.
        task.filename = sanitizeFilename(task.filename);
        if (!files.config.folders.contains(task.folder_id)) ++orphaned;
        incoming.push_back(std::move(task));
    }

    const std::vector<DownloadTask> queued = queue.all();
    std::vector<const DownloadTask*> settled;
    for (const std::vector<DownloadTask>* records : {&queued, &std::as_const(incoming)}) {
        for (const DownloadTask& task : *records) {
            if (task.filename_settled) settled.push_back(&task);
        }
    }
    // Decided for all before any part is forgotten, so that two records of one name both lose it.
    std::vector<DownloadTask*> losing;
    for (DownloadTask& task : incoming) {
        if (task.filename_settled && !keepsPart(task, files.config, settled)) losing.push_back(&task);
    }
    for (DownloadTask* task : losing) forgetPart(*task);

    const size_t imported = incoming.size();
    for (DownloadTask& task : incoming) queue.add(std::move(task));
    if (imported > 0) {
        if (auto saved = files.saveQueue(queue.all()); !saved) return saved;
    }
    ImportReport report = importedQueueReport(imported, existing, orphaned, command.input);
    result.output = std::move(report.output);
    result.errors = std::move(report.errors);
    return {};
}

// `--default-folder`, which is read before any file is touched: whether the default folder is replaced.
std::expected<bool, CliError> replacesDefaultFolder(const std::string& value) {
    if (value == "keep") return false;
    if (value == "replace") return true;
    return invalidInput(std::format("invalid --default-folder {}: expected keep or replace", dwso::quoted(value)));
}

// Replaces config.toml with `next`, which gets the default folder first, and gives the line about that folder.
std::expected<std::string, CliError> replaceConfig(Loaded& files, bool replace, Config next) {
    std::string summary = carryDefaultFolder(replace, files.config_file.error() ? nullptr : &files.config, next);
    if (const auto saved = files.saveConfig(next, true); !saved) return std::unexpected(saved.error());
    return summary;
}

Done run(const command::ImportConfig& command, const FileContext& context, CommandResult& result) {
    const auto replace = replacesDefaultFolder(command.default_folder);
    if (!replace) return std::unexpected(replace.error());
    const auto data = readInput(command.input);
    if (!data) return std::unexpected(data.error());
    auto next = decodeConfig(*data, command.input, context.default_directory);
    if (!next) return invalidInput(next.error().message);

    Loaded files = load(context, result);
    const auto summary = replaceConfig(files, *replace, std::move(*next));
    if (!summary) return std::unexpected(summary.error());
    result.output = importedConfigText(command.input, *summary);
    return {};
}

// ----- test -----

Done run(const command::TestResetConfig& command, const FileContext& context, CommandResult& result) {
    const auto replace = replacesDefaultFolder(command.default_folder);
    if (!replace) return std::unexpected(replace.error());
    Loaded files = load(context, result);
    const auto summary = replaceConfig(files, *replace, defaultConfig(context.default_directory));
    if (!summary) return std::unexpected(summary.error());
    result.output = resetConfigText(*summary);
    return {};
}

Done run(const command::TestGenerateTasks& command, const FileContext& context, CommandResult& result) {
    Loaded files = load(context, result);
    if (auto writable = files.writable(); !writable) return writable;
    std::string folder = defaultFolderId(files.config);
    if (command.folder) {
        auto given = resolveFolderId(files.config, *command.folder);
        if (!given) return invalidInput("unknown folder");
        folder = std::move(*given);
    }
    Queue queue(std::move(files.tasks));
    for (uint64_t i = 0; i < command.count; ++i) {
        queue.add(newTask(std::format("http://example.com/test_file_{}.zip", i), folder, files.config, now()));
    }
    result.output = generatingText(command.count);
    if (command.count > 0) {
        if (auto saved = files.saveQueue(queue.all()); !saved) return saved;
    }
    result.output += generatedText(command.count);
    return {};
}

Done run(const command::TestResetQueue& /*command*/, const FileContext& context, CommandResult& result) {
    Loaded files = load(context, result);
    if (auto writable = files.writable(); !writable) return writable;
    const size_t removed = files.tasks.size();
    if (removed > 0) {
        if (auto saved = files.saveQueue({}); !saved) return saved;
    }
    result.output = queueResetText(removed);
    return {};
}

// ----- debug -----

// These show the records as the file has them: a running daemon may be downloading what is marked so.

Done run(const command::DebugManagerState& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    const auto active =
            static_cast<size_t>(std::ranges::count(files.tasks, DownloadStatus::Downloading, &DownloadTask::status));
    result.output = command.json ? managerStateJson(files.tasks, active) : managerStateText(files.tasks, active);
    return {};
}

Done run(const command::DebugFolderSlots& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    result.output = command.json ? folderSlotsJson(files.tasks) : folderSlotsText(files.tasks);
    return {};
}

Done run(const command::DebugTask& command, const FileContext& context, CommandResult& result) {
    const auto id = Uuid::parse(command.id);
    if (!id) return invalidInput("Invalid UUID format");
    const Loaded files = load(context, result);
    const auto task = std::ranges::find(files.tasks, *id, &DownloadTask::id);
    if (task == files.tasks.end()) return notFound("Task not found");
    result.output = command.json ? taskJson(*task, false) : debugTaskText(*task);
    return {};
}

Done run(const command::DebugValidateConfig& /*command*/, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    const Config& config = files.config;
    std::vector<std::string> issues;
    if (files.config_file.error()) {
        issues.push_back("config.toml could not be loaded: " + *files.config_file.error());
    }
    if (!isThere(pathFromText(config.download.default_directory))) {
        issues.push_back("Default directory does not exist: " + config.download.default_directory);
    }
    if (config.download.max_concurrent == 0) issues.emplace_back("max_concurrent cannot be 0");
    // A missing directory is none: the next start creates it.
    if (config.scripts.enabled) {
        const std::filesystem::path scripts = scriptsDirectory(context.config_dir, config.scripts);
        if (nameTaken(scripts) && !isDirectory(scripts)) {
            issues.push_back("Scripts directory is not a directory: " + pathText(scripts));
        }
    }
    for (const auto& [id, folder] : config.folders) {
        if (!isThere(pathFromText(folder.save_path))) {
            issues.push_back(std::format("Folder '{}' save path does not exist: {}", id, folder.save_path));
        }
    }
    result.output = validationText(issues);
    result.code = issues.empty() ? exit_code::kSuccess : exit_code::kError;
    return {};
}

Done run(const command::DebugCheckQueue& command, const FileContext& context, CommandResult& result) {
    const Loaded files = load(context, result);
    std::vector<std::string> issues;
    if (files.queue_error) issues.push_back("queue.json could not be loaded: " + *files.queue_error);
    std::set<Uuid> seen;
    for (const DownloadTask& task : files.tasks) {
        if (!seen.insert(task.id).second) issues.push_back("Duplicate task ID: " + task.id.text());
    }
    for (const DownloadTask& task : files.tasks) {
        const std::filesystem::path path = pathFromText(task.save_path);
        if (!isThere(path) && !isThere(path.parent_path())) {
            issues.push_back(std::format("Task {} has invalid save path: {}", task.id.text(), task.save_path));
        }
    }
    for (const DownloadTask& task : files.tasks) {
        if (task.url.empty()) issues.push_back(std::format("Task {} has empty URL", task.id.text()));
    }
    result.output =
            command.json ? queueCheckJson(files.tasks.size(), issues) : queueCheckText(files.tasks.size(), issues);
    result.code = issues.empty() ? exit_code::kSuccess : exit_code::kError;
    return {};
}

}  // namespace

std::string carryDefaultFolder(bool replace, const Config* current, Config& next) {
    if (replace) return "Default folder: replaced";
    if (!current) {
        return "Default folder: replaced (the current config.toml did not load, so there is nothing to keep)";
    }
    const std::optional<std::string> key = folderIdByName(*current, kDefaultFolderName);
    if (!key) return "Default folder: replaced (the current configuration has none)";
    std::erase_if(next.folders,
                  [&key](const auto& entry) { return entry.second.name == kDefaultFolderName && entry.first != *key; });
    // Also in the place of a new folder of the same key.
    next.folders.insert_or_assign(*key, current->folders.at(*key));
    return "Default folder: kept " + *key;
}

CommandResult runFileCommand(const Command& command, const FileContext& context) {
    CommandResult result;
    const Done done = std::visit(
            [&](const auto& body) -> Done {
                if constexpr (requires { run(body, context, result); }) {
                    return run(body, context, result);
                } else {
                    return refused("this command does not work on the files");
                }
            },
            command);
    if (!done) {
        result.errors = std::format("Error: {}\n", done.error().message);
        result.code = done.error().code;
    }
    return result;
}

}  // namespace dwso
