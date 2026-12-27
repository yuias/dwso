#include "tui/view/help.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "tui/fit.h"

namespace dwso::tui {
namespace {

constexpr int kWidth = 76;
// Before the keys of a line, and between them and what they do.
constexpr int kIndent = 2;
constexpr int kGap = 2;

constexpr auto kMain = std::to_array<HelpLine>({
        {KeyAction::MoveUp, "help-action-move-up"},
        {KeyAction::MoveDown, "help-action-move-down"},
        {KeyAction::MoveToTop, "help-action-move-to-top"},
        {KeyAction::MoveToBottom, "help-action-move-to-bottom"},
        {KeyAction::PageUp, "help-action-page-up"},
        {KeyAction::PageDown, "help-action-page-down"},
        // Those of the message files name the tabs of settings, which this interface does not have.
        {KeyAction::FocusNextPane, "tui-help-next-pane"},
        {KeyAction::FocusPrevPane, "tui-help-prev-pane"},
        {KeyAction::FocusLeft, "help-action-focus-left"},
        {KeyAction::FocusRight, "help-action-focus-right"},
        {KeyAction::SelectItem, "help-action-select-item"},
        {KeyAction::ToggleSelection, "help-action-toggle-selection"},
        {KeyAction::SelectAll, "help-action-select-all"},
        {KeyAction::DeselectAll, "help-action-deselect-all"},
        {KeyAction::AddDownload, "help-action-add-download"},
        {KeyAction::DeleteDownload, "help-action-delete-download"},
        {KeyAction::ToggleDownload, "help-action-toggle-download"},
        {KeyAction::RetryDownload, "help-action-retry-download"},
        {KeyAction::ResumeAll, "help-action-resume-all"},
        {KeyAction::PauseAll, "help-action-pause-all"},
        {KeyAction::OpenContextMenu, "help-action-open-context-menu"},
        {KeyAction::EditItem, "help-action-edit-item"},
        {KeyAction::ToggleDetails, "help-action-toggle-details"},
        {KeyAction::CycleDetailsPosition, "help-action-cycle-details-position"},
        {KeyAction::OpenSearch, "help-action-open-search"},
        {KeyAction::OpenHelp, "help-action-open-help"},
        {KeyAction::SwitchFolder, "help-action-switch-folder"},
});
constexpr auto kMenusAndDialogs = std::to_array<HelpLine>({
        {KeyAction::Back, "help-action-back"},
        {KeyAction::ConfirmYes, "help-action-confirm-yes"},
        {KeyAction::ConfirmNo, "help-action-confirm-no"},
});
constexpr auto kSystem = std::to_array<HelpLine>({
        {KeyAction::Quit, "help-action-quit"},
        {KeyAction::Undo, "help-action-undo"},
        {KeyAction::ReloadConfig, "tui-help-reload-config"},
});
constexpr std::array<HelpSection, 3> kSections{{
        {"help-section-main", kMain},
        {"help-section-menus-dialogs", kMenusAndDialogs},
        {"help-section-system", kSystem},
}};

std::string keysOf(const KeyBindings& bindings, KeyAction action) {
    std::string keys;
    for (const std::string& key : bindings.labels(action)) {
        // It has the main screen only for the keys that nothing else has there.
        if (action == KeyAction::ReloadConfig) {
            const std::optional<KeyPress> press = parseKey(key);
            if (!press || bindings.resolve(KeyContext::Normal, *press) != action) continue;
        }
        if (!keys.empty()) keys += ", ";
        keys += key;
    }
    return keys.empty() ? "-" : keys;
}

}  // namespace

std::span<const HelpSection> helpSections() { return kSections; }

void drawHelp(ftxui::Screen& screen, Help& help, const Translator& translator, const KeyBindings& bindings,
              const ProgramInfo& program, const Area& room, std::vector<Hit>& hits) {
    const int width = std::min(kWidth, room.width);
    const int inner = std::max(0, width - kCardFrame);

    int key_width = 0;
    for (const HelpSection& section : kSections) {
        for (const HelpLine& line : section.lines) {
            key_width = std::max(key_width, ftxui::string_width(keysOf(bindings, line.action)));
        }
    }
    key_width = std::min(key_width, inner / 2);

    ftxui::Elements lines;
    // A name at the left and what belongs to it beside it, each in as many lines as it takes.
    const auto pair = [&lines, inner](const std::string& name, const std::string& value, int name_width) {
        const int value_width = inner - kIndent - name_width - kGap;
        const std::vector<std::string> names = wrapText(name, name_width);
        const std::vector<std::string> values = wrapText(value, value_width);
        for (size_t i = 0; i < std::max(names.size(), values.size()); ++i) {
            lines.push_back(cell(std::string(kIndent, ' ') + padded(i < names.size() ? names[i] : "", name_width) +
                                         std::string(kGap, ' ') + (i < values.size() ? values[i] : ""),
                                 inner));
        }
    };
    for (const HelpSection& section : kSections) {
        lines.push_back(ftxui::bold(cell(translator.text(section.title_id), inner)));
        for (const HelpLine& line : section.lines) {
            pair(keysOf(bindings, line.action), translator.text(line.text_id), key_width);
        }
        lines.push_back(cell("", inner));
    }
    const std::string version = translator.text("gui-about-version");
    const std::string pipe = translator.text("gui-about-pipe");
    const int label_width =
            std::min(std::max(ftxui::string_width(version), ftxui::string_width(pipe)), std::max(0, inner / 2));
    pair(version, program.version, label_width);
    pair(pipe, program.pipe, label_width);

    const auto total = static_cast<int>(lines.size());
    const Area area = middleOf(room, width, total + 2);
    help.seen = std::max(0, area.height - 2);
    help.top = std::clamp(help.top, 0, std::max(0, total - help.seen));
    drawCard(screen, area, translator.text("tui-help"), lines, help.top);
    addCardHits(hits, screen, area);
}

}  // namespace dwso::tui
