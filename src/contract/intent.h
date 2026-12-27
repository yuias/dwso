#ifndef DWSO_CONTRACT_INTENT_H_
#define DWSO_CONTRACT_INTENT_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "base/uuid.h"
#include "model/config.h"

// What the user asks the core for. A front end sends these and never changes the queue itself.

namespace dwso {

// What one drop offered, as raw bytes of the formats of the wire, and the files that it listed. A format that was not
// offered, or was larger than what is taken, is empty.
struct DroppedData {
    std::optional<std::string> url_w{};          // `UniformResourceLocatorW`: UTF-16LE
    std::optional<std::string> moz_url{};        // `text/x-moz-url`: UTF-16LE, the URL on the first line
    std::optional<std::string> text_w{};         // `CF_UNICODETEXT`: UTF-16LE
    std::optional<std::string> url_a{};          // `UniformResourceLocator`: bytes of the code page of Windows
    std::vector<std::filesystem::path> paths{};  // of `CF_HDROP`
    size_t skipped_paths = 0;                    // beyond the most that are taken
    size_t too_large = 0;                        // formats that were left out because they were too large
};

// The clipboard: its text, and its HTML when it has any.
struct PastedData {
    std::string text{};
    std::optional<std::string> html{};
};

// The input of one drop or paste, from which no URL has been taken yet.
using UrlInput = std::variant<DroppedData, PastedData>;

// Where rows move to.
enum class ReorderTo { Up, Down, Top, Bottom };

namespace intent {

struct SelectFolder {
    std::string folder{};
};
struct Focus {
    std::optional<Uuid> id{};
};
// One URL as typed.
struct Add {
    std::string url{};
    std::string referrer{};
    bool expand = false;  // takes a range such as `[1-10]` in it
    std::string folder{};
};
// A drop or a paste.
struct Register {
    UrlInput input{};
    std::string folder{};
};
struct Preview {
    uint64_t request = 0;  // tells the answer which request it is of
    std::string url{};
    std::string referrer{};
    std::string folder{};  // whose headers the request has
};
// Starts or pauses, as the status of `reference` asks for.
struct Toggle {
    std::optional<Uuid> reference{};
    std::vector<Uuid> targets{};
};
struct Retry {
    std::vector<Uuid> targets{};
};
struct Delete {
    std::vector<Uuid> targets{};
};
struct UndoDelete {};
struct Reorder {
    std::vector<Uuid> targets{};
    ReorderTo to = ReorderTo::Up;
};
struct ChangeFolder {
    std::vector<Uuid> targets{};
    std::string folder{};
};
// Of the edit dialog. What was not changed is nothing.
struct EditItems {
    std::vector<Uuid> targets{};
    std::optional<std::string> save_path{};
    std::optional<std::string> referrer{};  // empty: that of the folder or the application again
    std::optional<std::string> filename{};
};
struct OpenFolder {
    Uuid id{};
};
struct ResumeAll {};
struct PauseAll {};
struct StartFolder {
    std::string folder{};
};
struct StopFolder {
    std::string folder{};
};
struct DeleteFolderTasks {
    std::string folder{};
};
struct ClearHistory {};
struct SetMaxConcurrent {
    uint32_t limit = 0;
};
struct OpenSettings {};
struct ApplySettings {
    uint64_t request = 0;  // tells the answer which dialog and which OK it is of
    Config original{};     // with which the dialog opened; only what `draft` changes of it is applied
    Config draft{};
};
struct CreateFolder {};
struct DeleteFolder {
    std::string folder{};
};
struct ReloadConfig {};
struct ReloadScripts {};
struct Quit {};

}  // namespace intent

using Intent =
        std::variant<intent::SelectFolder, intent::Focus, intent::Add, intent::Register, intent::Preview,
                     intent::Toggle, intent::Retry, intent::Delete, intent::UndoDelete, intent::Reorder,
                     intent::ChangeFolder, intent::EditItems, intent::OpenFolder, intent::ResumeAll, intent::PauseAll,
                     intent::StartFolder, intent::StopFolder, intent::DeleteFolderTasks, intent::ClearHistory,
                     intent::SetMaxConcurrent, intent::OpenSettings, intent::ApplySettings, intent::CreateFolder,
                     intent::DeleteFolder, intent::ReloadConfig, intent::ReloadScripts, intent::Quit>;

// The name of the request in `snake_case`, as the mock writes it in `data-intent`.
std::string_view intentName(const Intent& intent);

}  // namespace dwso

#endif  // DWSO_CONTRACT_INTENT_H_
