#include "ui/settings/draft.h"

#include <charconv>
#include <system_error>
#include <tuple>
#include <utility>

#include "base/utf.h"
#include "model/config_changes.h"

namespace dwso {
namespace {

struct Parsed {
    bool taken = false;
    std::optional<uint32_t> value{};  // nothing: unset
};

Parsed parse(const Number& number, std::string_view text) {
    text = trimWhiteSpace(text);
    if (text.empty()) return {.taken = number.optional()};
    uint32_t value = 0;
    const char* const end = text.data() + text.size();
    const std::from_chars_result read = std::from_chars(text.data(), end, value);
    if (read.ec != std::errc() || read.ptr != end) return {};
    if (number.fontSize()) {
        // A file can hold another size, which is brought into the range where it is used.
        if (Gui{.font_size = value}.fontSize() != value) return {};
    } else if (number.kind != Number::Kind::RetryCount && value == 0) {
        return {};
    }
    return {.taken = true, .value = value};
}

std::optional<uint32_t> read(const Config& config, const Number& number) {
    using enum Number::Kind;
    switch (number.kind) {
        case MaxConcurrent: return config.download.max_concurrent;
        case MaxPerFolder: return config.download.max_concurrent_per_folder;
        case MaxFolders: return config.download.parallel_folder_count;
        case RetryCount: return config.download.retry_count;
        case FontSize: return config.gui.font_size;
        case LogFontSize: return config.gui.log_font_size;
        case FolderLimit: {
            const auto folder = config.folders.find(number.folder);
            return folder == config.folders.end() ? std::nullopt : folder->second.max_concurrent;
        }
    }
    return std::nullopt;
}

// A number that has to be set keeps its value when there is none to write.
void write(Config& config, const Number& number, std::optional<uint32_t> value) {
    using enum Number::Kind;
    switch (number.kind) {
        case MaxConcurrent: config.download.max_concurrent = value.value_or(config.download.max_concurrent); break;
        case MaxPerFolder: config.download.max_concurrent_per_folder = value; break;
        case MaxFolders: config.download.parallel_folder_count = value; break;
        case RetryCount: config.download.retry_count = value.value_or(config.download.retry_count); break;
        case FontSize: config.gui.font_size = value.value_or(config.gui.font_size); break;
        case LogFontSize: config.gui.log_font_size = value.value_or(config.gui.log_font_size); break;
        case FolderLimit: {
            const auto folder = config.folders.find(number.folder);
            if (folder != config.folders.end()) folder->second.max_concurrent = value;
            break;
        }
    }
}

}  // namespace

Tab Number::tab() const {
    switch (kind) {
        case Kind::FontSize:
        case Kind::LogFontSize: return Tab::Appearance;
        case Kind::FolderLimit: return Tab::Folders;
        default: return Tab::Downloads;
    }
}

bool Number::optional() const {
    return kind == Kind::MaxPerFolder || kind == Kind::MaxFolders || kind == Kind::FolderLimit;
}

bool Number::fontSize() const { return kind == Kind::FontSize || kind == Kind::LogFontSize; }

Draft::Draft(Config config) : original_(std::move(config)), config_(original_) {}

Config& Draft::edit() {
    ++revision_;
    return config_;
}

std::string Draft::text(const Number& number) const {
    if (const auto typed = typed_.find(number); typed != typed_.end()) return typed->second;
    const std::optional<uint32_t> value = read(config_, number);
    return value ? std::to_string(*value) : std::string();
}

void Draft::type(const Number& number, std::string text) {
    ++revision_;
    if (const Parsed parsed = parse(number, text); parsed.taken) write(config_, number, parsed.value);
    typed_.insert_or_assign(number, std::move(text));
}

void Draft::inherit(const Number& number) {
    ++revision_;
    typed_.erase(number);
    write(config_, number, std::nullopt);
}

std::optional<Number> Draft::firstWrong() const {
    const auto place = [](const Number& number) { return std::tuple(number.tab(), number.kind, number.folder); };
    std::optional<Number> first;
    for (const auto& [number, text] : typed_) {
        if (!parse(number, text).taken && (!first || place(number) < place(*first))) first = number;
    }
    return first;
}

bool Draft::changed() const { return firstWrong() || !sameSettings(config_, original_); }

void Draft::rebase(Config incoming) {
    Config merged = mergeChanges(config_, original_, incoming);
    // A box whose number the user did not change takes the new one.
    std::erase_if(typed_, [this, &merged](const auto& entry) {
        const auto& [number, text] = entry;
        if (number.kind == Number::Kind::FolderLimit && !merged.folders.contains(number.folder)) return true;
        const Parsed parsed = parse(number, text);
        return parsed.taken && parsed.value == read(original_, number);
    });
    original_ = std::move(incoming);
    config_ = std::move(merged);
}

void Draft::folderCreated(const std::string& id, const Config& config) {
    const auto folder = config.folders.find(id);
    if (folder == config.folders.end()) return;
    original_.folders.insert_or_assign(id, folder->second);
    config_.folders.insert_or_assign(id, folder->second);
}

void Draft::folderDeleted(const std::string& id) {
    original_.folders.erase(id);
    config_.folders.erase(id);
    typed_.erase({.kind = Number::Kind::FolderLimit, .folder = id});
}

}  // namespace dwso
