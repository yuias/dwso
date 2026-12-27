#ifndef DWSO_UI_SETTINGS_DRAFT_H_
#define DWSO_UI_SETTINGS_DRAFT_H_

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "model/config.h"

// The settings as the dialog changes them, before OK sends them.

namespace dwso {

// The tabs of the settings, in the order in which they are shown.
enum class Tab { General, Downloads, Scripts, Folders, Appearance };

// A setting that is typed as a number.
struct Number {
    enum class Kind { MaxConcurrent, MaxPerFolder, MaxFolders, RetryCount, FontSize, LogFontSize, FolderLimit };

    Kind kind = Kind::MaxConcurrent;
    std::string folder{};  // the key, of FolderLimit

    auto operator<=>(const Number&) const = default;
    Tab tab() const;
    // Whether an empty box leaves the number unset.
    bool optional() const;
    bool fontSize() const;
};

class Draft {
public:
    explicit Draft(Config config);

    // With which the dialog opened, or what the core has read since.
    const Config& original() const { return original_; }
    const Config& config() const { return config_; }
    // To change the settings. Call it only for a change, because it raises the revision.
    Config& edit();

    // What the box of a number shows: what was typed, else the value.
    std::string text(const Number& number) const;
    // Whether the box holds what was typed into it, which also a text that is no number does.
    bool typed(const Number& number) const { return typed_.contains(number); }
    // A number that the text says goes into the settings. The text is kept, so that it is not rewritten while it is
    // typed.
    void type(const Number& number, std::string text);
    // Takes the number of a folder back to that of the application.
    void inherit(const Number& number);
    // The first box, in the order of the tabs, whose text is not taken.
    std::optional<Number> firstWrong() const;
    // Whether OK has anything to say about the draft.
    bool changed() const;
    // Counts the edits of the user, so that a message goes with the next one.
    uint64_t revision() const { return revision_; }

    // Takes a configuration that was read while the dialog is open as the new original. What the user changed stays,
    // and everything else takes the new value.
    void rebase(Config incoming);
    void folderCreated(const std::string& id, const Config& config);
    void folderDeleted(const std::string& id);

private:
    Config original_;
    Config config_;
    std::map<Number, std::string> typed_{};  // of the boxes that were edited
    uint64_t revision_ = 0;
};

}  // namespace dwso

#endif  // DWSO_UI_SETTINGS_DRAFT_H_
