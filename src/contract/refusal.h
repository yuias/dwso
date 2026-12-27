#ifndef DWSO_CONTRACT_REFUSAL_H_
#define DWSO_CONTRACT_REFUSAL_H_

#include <cstddef>
#include <optional>
#include <string>
#include <variant>

// Why the core refused something, as data. The words are chosen where it is shown.

namespace dwso {

struct Refusal {
    enum class Kind {
        FolderNotFound,
        EmptyFolderName,
        EmptyDefaultDirectory,
        EmptyFolderSavePath,
        DuplicateFolderName,
        DefaultFolderRename,
        DefaultFolderDelete,
        FolderBusy,
        ReloadWhileActive,
        ScriptsDisabled,
        ReloadScripts,
        ReloadConfig,
        Validation,
        NotSaved
    };

    Kind kind = Kind::Validation;
    std::string detail{};  // the folder, the name or the message of the failure, as the kind has one
    size_t count = 0;      // of FolderBusy: the downloads that are busy

    bool operator==(const Refusal&) const = default;
};

// The fields of the settings.
enum class AppSettingsField {
    Language,
    SkipDownloadPreview,
    UserAgent,
    ReferrerPolicy,
    RetryCount,
    MaxConcurrent,
    MaxConcurrentPerFolder,
    MaxActiveFolders,
    ScriptsEnabled,
    DefaultDirectory
};

enum class FolderSettingsField {
    Name,
    SavePath,
    AutoDate,
    AutoStart,
    PreventDuplicateUrl,
    Scripts,
    MaxConcurrent,
    UserAgent,
    ReferrerPolicy,
    Headers
};

struct FolderSettingsTarget {
    std::string folder{};
    FolderSettingsField field = FolderSettingsField::Name;

    bool operator==(const FolderSettingsTarget&) const = default;
};

// The `[gui]` settings.
struct GuiSettingsTarget {
    bool operator==(const GuiSettingsTarget&) const = default;
};

using SettingsTarget = std::variant<AppSettingsField, FolderSettingsTarget, GuiSettingsTarget>;

// Why a draft of the settings was refused. Nothing of it was applied.
struct SettingsRefusal {
    Refusal refusal{};
    std::optional<SettingsTarget> target{};  // nothing when no single field is to blame

    bool operator==(const SettingsRefusal&) const = default;
};

}  // namespace dwso

#endif  // DWSO_CONTRACT_REFUSAL_H_
