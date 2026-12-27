#include "contract/notice_text.h"

#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "contract/notice.h"
#include "contract/refusal.h"
#include "contract/translator.h"
#include "model/url.h"

namespace dwso {
namespace {

std::string_view labelId(AppSettingsField field) {
    switch (field) {
        case AppSettingsField::Language: return "settings-app-language";
        case AppSettingsField::SkipDownloadPreview: return "settings-app-skip-download-preview";
        case AppSettingsField::UserAgent: return "settings-app-user-agent";
        case AppSettingsField::ReferrerPolicy: return "settings-app-referrer-policy";
        case AppSettingsField::RetryCount: return "settings-app-retry-count";
        case AppSettingsField::MaxConcurrent: return "settings-app-max-concurrent";
        case AppSettingsField::MaxConcurrentPerFolder: return "settings-app-max-concurrent-per-folder";
        case AppSettingsField::MaxActiveFolders: return "settings-app-max-active-folders";
        case AppSettingsField::ScriptsEnabled: return "settings-app-scripts-enabled";
        case AppSettingsField::DefaultDirectory: return "settings-app-default-directory";
    }
    return "";
}

struct Writer {
    const Translator& translator;

    std::string counted(std::string_view id, size_t count) const {
        return translator.text(id, {{"count", std::to_string(count)}});
    }

    static std::string joined(const std::vector<std::string>& parts) {
        std::string line;
        for (const std::string& part : parts) {
            if (!line.empty()) line += "; ";
            line += part;
        }
        return line;
    }

    // The parts about files that were not read.
    void addFileParts(size_t skipped_files, size_t too_large, std::vector<std::string>& parts) const {
        if (skipped_files > 0) parts.push_back(counted("gui-notice-files-skipped", skipped_files));
        if (too_large > 0) parts.push_back(counted("gui-notice-too-large", too_large));
    }

    std::string operator()(const notice::Added& added) const {
        const AddSummary& summary = added.summary;
        std::vector<std::string> parts;
        if (summary.added == 1) {
            parts.push_back(translator.text("gui-notice-added-one", {{"folder", added.folder}}));
        } else if (summary.added > 1) {
            parts.push_back(translator.text("gui-notice-added",
                                            {{"count", std::to_string(summary.added)}, {"folder", added.folder}}));
        }
        if (summary.duplicates > 0) parts.push_back(counted("status-add-duplicates", summary.duplicates));
        if (summary.invalid_ranges > 0) parts.push_back(counted("status-add-invalid-range", summary.invalid_ranges));
        // One line has no room for up to 1,000 errors, which are mostly the same one; the log of each download has its
        // own.
        if (!summary.start_errors.empty()) {
            parts.push_back(translator.text(
                    "status-add-start-failed",
                    {{"count", std::to_string(summary.start_errors.size())}, {"error", summary.start_errors.front()}}));
        }
        if (summary.truncated) parts.push_back(counted("status-add-truncated", kMaxUrlsPerRegistration));
        addFileParts(added.skipped_files, added.too_large, parts);
        return joined(parts);
    }

    std::string operator()(const notice::NoUrl& none) const {
        std::vector<std::string> parts{translator.text("gui-notice-no-url")};
        addFileParts(none.skipped_files, none.too_large, parts);
        return joined(parts);
    }

    std::string operator()(const notice::Busy& busy) const { return counted("gui-notice-busy", busy.count); }

    std::string operator()(const notice::Skipped& skipped) const {
        return counted("status-item-edit-skipped", skipped.count);
    }

    std::string operator()(const notice::NotStarted& not_started) const {
        return counted("gui-notice-not-started", not_started.count);
    }

    std::string operator()(const notice::Restored& restored) const {
        std::vector<std::string> parts;
        if (restored.restored > 0) parts.push_back(counted("gui-notice-restored", restored.restored));
        if (restored.refused > 0) parts.push_back(counted("gui-notice-not-restored", restored.refused));
        if (restored.not_started > 0) parts.push_back(counted("gui-notice-not-started", restored.not_started));
        return joined(parts);
    }

    std::string operator()(const notice::NotMoved& not_moved) const {
        return counted("gui-notice-not-moved", not_moved.count);
    }

    std::string operator()(const notice::OpenFailed& failed) const {
        return translator.text("gui-notice-open-failed", {{"path", failed.path}});
    }

    std::string operator()(const notice::Failed& failed) const {
        const Refusal& refusal = failed.refusal;
        const auto with = [this, &refusal](std::string_view id, std::string_view name) {
            return translator.text(id, {{name, refusal.detail}});
        };
        using enum Refusal::Kind;
        switch (refusal.kind) {
            case FolderNotFound: return with("cmd-error-folder-not-found", "folder");
            case EmptyFolderName: return translator.text("cmd-error-empty-folder-name");
            case EmptyDefaultDirectory: return translator.text("cmd-error-empty-default-directory");
            case EmptyFolderSavePath: return translator.text("cmd-error-empty-folder-save-path");
            case DuplicateFolderName: return with("cmd-error-duplicate-folder-name", "name");
            case DefaultFolderRename: return translator.text("cmd-error-default-folder-rename");
            case DefaultFolderDelete: return translator.text("cmd-error-default-folder-delete");
            // The downloads go to History when their runs end, which the message of the command line does not say.
            case FolderBusy: return counted("gui-notice-folder-busy", refusal.count);
            case ReloadWhileActive: return translator.text("cmd-error-reload-active-downloads");
            case ScriptsDisabled: return translator.text("cmd-error-scripts-disabled");
            case ReloadScripts: return with("cmd-error-reload-scripts", "error");
            case ReloadConfig: return with("cmd-error-reload-config", "error");
            case Validation: return with("cmd-error-validation-failed", "error");
            case NotSaved: return with("cmd-error-save-config", "error");
        }
        return {};
    }

    std::string operator()(const notice::SaveFailed& failed) const {
        return translator.text("gui-notice-save-failed", {{"error", failed.error}});
    }

    std::string operator()(const notice::ConfigReloaded& /*done*/) const {
        return translator.text("cmd-success-config-reloaded");
    }

    std::string operator()(const notice::ScriptsReloaded& /*done*/) const {
        return translator.text("cmd-success-scripts-reloaded");
    }

    std::string operator()(const notice::RestartRequired& restart) const {
        std::vector<std::string> parts;
        for (const AppSettingsField field : restart.fields) {
            const std::string label = translator.text(labelId(field));
            parts.push_back(translator.text("settings-restart-notice", {{"label", label}}));
        }
        return joined(parts);
    }

    std::string operator()(const notice::FontMissing& missing) const {
        return translator.text("gui-notice-font-missing", {{"name", missing.name}});
    }

    std::string operator()(const notice::ClipboardBusy& /*busy*/) const {
        return translator.text("gui-notice-clipboard-busy");
    }

    std::string operator()(const notice::ClipboardTooLarge& /*large*/) const {
        return translator.text("gui-notice-clipboard-too-large");
    }

    std::string operator()(const notice::DrawingFailed& failed) const {
        return translator.text("gui-drawing-failed", {{"error", failed.error}});
    }
};

}  // namespace

std::string noticeText(const Translator& translator, const Notice& notice) {
    return std::visit(Writer{translator}, notice);
}

}  // namespace dwso
