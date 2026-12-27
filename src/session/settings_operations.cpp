#include "session/settings_operations.h"

#include <algorithm>
#include <cstddef>
#include <format>
#include <memory>
#include <utility>

#include "base/utf.h"
#include "base/uuid.h"
#include "engine/store.h"
#include "model/config_changes.h"
#include "model/settings.h"

namespace dwso {
namespace {

std::unexpected<SettingsRefusal> refused(Refusal::Kind kind, std::optional<SettingsTarget> target,
                                         std::string detail = {}) {
    return std::unexpected(SettingsRefusal{.refusal = {.kind = kind, .detail = std::move(detail)}, .target = target});
}

// The field of a problem, among those that the draft can have caused it with.
std::optional<SettingsTarget> targetOf(const ConfigProblem& problem, const Config& original, const Config& draft) {
    using enum ConfigProblem::Kind;
    switch (problem.kind) {
        case Concurrency:
            if (draft.download.parallel_folder_count != original.download.parallel_folder_count) {
                return AppSettingsField::MaxActiveFolders;
            }
            if (draft.download.max_concurrent_per_folder != original.download.max_concurrent_per_folder) {
                return AppSettingsField::MaxConcurrentPerFolder;
            }
            if (draft.download.max_concurrent != original.download.max_concurrent) {
                return AppSettingsField::MaxConcurrent;
            }
            return std::nullopt;
        case FolderScripts:
            return FolderSettingsTarget{.folder = problem.folder, .field = FolderSettingsField::Scripts};
        case FolderLimit:
            return FolderSettingsTarget{.folder = problem.folder, .field = FolderSettingsField::MaxConcurrent};
        case HeapLimit: return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace

std::expected<std::vector<AppSettingsField>, SettingsRefusal> applyDraft(Config& current, const Config& original,
                                                                         const Config& draft) {
    using enum Refusal::Kind;
    for (const auto& [id, folder] : draft.folders) {
        const auto before = original.folders.find(id);
        if (before != original.folders.end() && before->second != folder && !current.folders.contains(id)) {
            return refused(FolderNotFound, std::nullopt, id);
        }
    }

    // Only what the draft changed is trimmed and checked, so that a value that a file holds as it is stays.
    Config changed = draft;
    if (std::string& directory = changed.download.default_directory; directory != original.download.default_directory) {
        directory = trimWhiteSpace(directory);
        if (directory.empty()) return refused(EmptyDefaultDirectory, AppSettingsField::DefaultDirectory);
    }
    std::vector<std::string> renamed;
    for (auto& [id, folder] : changed.folders) {
        const auto before = original.folders.find(id);
        if (before == original.folders.end()) continue;
        const auto at = [&id](FolderSettingsField field) { return FolderSettingsTarget{.folder = id, .field = field}; };
        if (folder.name != before->second.name) {
            folder.name = std::string(trimWhiteSpace(folder.name));
            if (folder.name.empty()) return refused(EmptyFolderName, at(FolderSettingsField::Name));
            if (folder.name != before->second.name) renamed.push_back(id);
        }
        if (folder.save_path != before->second.save_path) {
            folder.save_path = std::string(trimWhiteSpace(folder.save_path));
            if (folder.save_path.empty()) return refused(EmptyFolderSavePath, at(FolderSettingsField::SavePath));
        }
    }
    // The folder `default` is found by its name, so it keeps it.
    for (const std::string& id : renamed) {
        const auto now = current.folders.find(id);
        if (now != current.folders.end() && now->second.name == kDefaultFolderName &&
            changed.folders.at(id).name != kDefaultFolderName) {
            return refused(DefaultFolderRename, FolderSettingsTarget{.folder = id, .field = FolderSettingsField::Name});
        }
    }

    Config merged = mergeChanges(changed, original, current);
    // Looked at when every rename is made, so that a swap of two names is taken.
    for (const std::string& id : renamed) {
        const auto folder = merged.folders.find(id);
        if (folder == merged.folders.end()) continue;
        const bool taken = std::ranges::any_of(merged.folders, [&](const auto& other) {
            return other.first != id && other.second.name == folder->second.name;
        });
        if (taken) {
            return refused(DuplicateFolderName, FolderSettingsTarget{.folder = id, .field = FolderSettingsField::Name},
                           folder->second.name);
        }
    }
    if (const std::vector<ConfigProblem> problems = configProblems(merged); !problems.empty()) {
        std::string texts;
        for (const ConfigProblem& problem : problems) {
            if (!texts.empty()) texts += ", ";
            texts += problem.text;
        }
        return refused(Validation, targetOf(problems.front(), original, draft), std::move(texts));
    }

    std::vector<AppSettingsField> restart;
    if (draft.download.retry_count != original.download.retry_count) restart.push_back(AppSettingsField::RetryCount);
    if (draft.scripts.enabled != original.scripts.enabled) restart.push_back(AppSettingsField::ScriptsEnabled);
    current = std::move(merged);
    return restart;
}

Refusal refusalOf(const ConfigError& error) {
    const Refusal::Kind kind =
            error.kind == ConfigError::Kind::NotSaved ? Refusal::Kind::NotSaved : Refusal::Kind::Validation;
    return {.kind = kind, .detail = error.message};
}

asio::awaitable<AppliedSettings> applySettings(Downloads& downloads, const StopFlag& stopped, Config original,
                                               Config draft) {
    // What applyDraft says is not part of a ConfigError. It is filled on the Store thread, and read when the change has
    // ended.
    const auto outcome = std::make_shared<std::expected<std::vector<AppSettingsField>, SettingsRefusal>>();
    const std::expected<void, ConfigError> updated = co_await stopped.after(
            downloads.updateConfig([outcome, original = std::move(original),
                                    draft = std::move(draft)](Config& config) -> std::expected<void, ConfigError> {
                *outcome = applyDraft(config, original, draft);
                if (*outcome) return {};
                return std::unexpected(ConfigError{.kind = ConfigError::Kind::Refused});
            }));
    AppliedSettings applied;
    if (updated) {
        applied.restart = std::move(**outcome);
    } else if (!*outcome) {
        applied.refusal = std::move(outcome->error());
    } else {
        applied.refusal = SettingsRefusal{.refusal = refusalOf(updated.error())};
    }
    co_return applied;
}

asio::awaitable<std::expected<std::string, Refusal>> createFolder(Downloads& downloads, const StopFlag& stopped) {
    const std::string id = Uuid::random().text();
    const std::expected<void, ConfigError> updated =
            co_await stopped.after(downloads.updateConfig([id](Config& config) -> std::expected<void, ConfigError> {
                size_t number = 1;
                while (folderIdByName(config, std::format("folder_{}", number))) ++number;
                Folder& folder = config.folders[id];
                folder.name = std::format("folder_{}", number);
                folder.save_path = config.download.default_directory;
                return {};
            }));
    if (!updated) co_return std::unexpected(refusalOf(updated.error()));
    co_return id;
}

}  // namespace dwso
