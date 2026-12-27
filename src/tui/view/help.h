#ifndef DWSO_TUI_VIEW_HELP_H_
#define DWSO_TUI_VIEW_HELP_H_

#include <ftxui/screen/screen.hpp>
#include <span>
#include <string_view>
#include <vector>

#include "contract/translator.h"
#include "front/program_info.h"
#include "tui/keys.h"
#include "tui/view/parts.h"

// The Help: what each action does and the keys that are bound to it.

namespace dwso::tui {

struct HelpLine {
    KeyAction action{};
    std::string_view text_id{};
};
struct HelpSection {
    std::string_view title_id{};
    std::span<const HelpLine> lines{};
};
// Every action that does something here.
std::span<const HelpSection> helpSections();

struct Help {
    int top = 0;   // the first line that is seen
    int seen = 0;  // the lines of the frame drawn last
};

// Over what is there, in the middle of `room`, followed by the version and the name of the control pipe.
void drawHelp(ftxui::Screen& screen, Help& help, const Translator& translator, const KeyBindings& bindings,
              const ProgramInfo& program, const Area& room, std::vector<Hit>& hits);

}  // namespace dwso::tui

#endif  // DWSO_TUI_VIEW_HELP_H_
