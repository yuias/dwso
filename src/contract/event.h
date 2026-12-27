#ifndef DWSO_CONTRACT_EVENT_H_
#define DWSO_CONTRACT_EVENT_H_

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "contract/notice.h"
#include "contract/refusal.h"
#include "contract/snapshot.h"
#include "model/config.h"

// What the core tells a front end.

namespace dwso {

// What the server says about a URL before it is added.
struct PreviewInfo {
    long status = 0;
    std::optional<uint64_t> size{};
    bool resume_supported = false;
    std::optional<std::string> filename{};
    std::optional<std::string> last_modified{};
    std::optional<std::string> etag{};
};

namespace ui_event {

struct SnapshotChanged {
    std::shared_ptr<const Snapshot> snapshot{};
};
struct Noticed {
    Notice notice{};
};
// The answer to the intent::Preview with the same `request`.
struct Previewed {
    uint64_t request = 0;
    std::expected<PreviewInfo, std::string> result{};
};
// Opens the settings, or refreshes them after a reload.
struct SettingsRead {
    Config config{};
    std::vector<std::string> script_files{};
};
// The answer to the intent::ApplySettings with the same `request`.
struct SettingsApplied {
    uint64_t request = 0;
    std::optional<SettingsRefusal> refusal{};  // nothing when the draft was applied
};
struct FolderCreated {
    std::string id{};
    Config config{};
    std::vector<std::string> script_files{};
};
struct FolderDeleted {
    std::string id{};
};
// The window is to close without a question.
struct Quit {};

}  // namespace ui_event

using UiEvent =
        std::variant<ui_event::SnapshotChanged, ui_event::Noticed, ui_event::Previewed, ui_event::SettingsRead,
                     ui_event::SettingsApplied, ui_event::FolderCreated, ui_event::FolderDeleted, ui_event::Quit>;

}  // namespace dwso

#endif  // DWSO_CONTRACT_EVENT_H_
