#ifndef DWSO_CONTRACT_NOTICE_H_
#define DWSO_CONTRACT_NOTICE_H_

#include <cstddef>
#include <string>
#include <variant>
#include <vector>

#include "contract/refusal.h"

// The result of one action of the user, as data.

namespace dwso {

// What became of the URLs of one add, drop or paste.
struct AddSummary {
    size_t added = 0;
    size_t duplicates = 0;                    // refused because the folder prevents duplicate URLs
    size_t invalid_ranges = 0;                // URLs with a range that cannot be expanded; they add nothing
    std::vector<std::string> start_errors{};  // of added downloads, which stay queued
    bool truncated = false;                   // URLs beyond kMaxUrlsPerRegistration were left out
};

namespace notice {

struct Added {
    std::string folder{};  // its name
    AddSummary summary{};
    size_t skipped_files = 0;  // dropped files that were not read
    size_t too_large = 0;      // formats and files that were left out because they were too large
};
struct NoUrl {
    size_t skipped_files = 0;
    size_t too_large = 0;
};
struct Busy {
    size_t count = 0;  // tasks that another operation holds
};
struct Skipped {
    size_t count = 0;  // tasks that an edit left out because they were not paused
};
struct NotStarted {
    size_t count = 0;  // downloads whose server is paused after too many failures
};
// Of an undo.
struct Restored {
    size_t restored = 0;
    size_t refused = 0;      // the queue has the same URL
    size_t not_started = 0;  // restored, but could not be started again
};
struct NotMoved {
    size_t count = 0;  // tasks that could not be moved to another folder
};
struct OpenFailed {
    std::string path{};  // of the folder that could not be opened
};
struct Failed {
    Refusal refusal{};
};
struct SaveFailed {
    std::string error{};
};
struct ConfigReloaded {};
struct ScriptsReloaded {};
struct RestartRequired {
    std::vector<AppSettingsField> fields{};  // changed, and in effect after a restart
};
struct FontMissing {
    std::string name{};  // a family of the settings that is not installed
};
struct ClipboardBusy {};
struct ClipboardTooLarge {};
// The way of drawing that the settings ask for could not be used, and the window goes on as it did.
struct DrawingFailed {
    std::string error{};
};

}  // namespace notice

using Notice =
        std::variant<notice::Added, notice::NoUrl, notice::Busy, notice::Skipped, notice::NotStarted, notice::Restored,
                     notice::NotMoved, notice::OpenFailed, notice::Failed, notice::SaveFailed, notice::ConfigReloaded,
                     notice::ScriptsReloaded, notice::RestartRequired, notice::FontMissing, notice::ClipboardBusy,
                     notice::ClipboardTooLarge, notice::DrawingFailed>;

// Whether anything was refused or left out, so that the notice is shown as an error.
bool isError(const Notice& notice);

}  // namespace dwso

#endif  // DWSO_CONTRACT_NOTICE_H_
