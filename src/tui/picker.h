#ifndef DWSO_TUI_PICKER_H_
#define DWSO_TUI_PICKER_H_

#include <ftxui/screen/screen.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "contract/snapshot.h"
#include "front/selection.h"
#include "tui/view/parts.h"

// The list of the folders from which one is picked: the folder that downloads move to, or the one that is shown.

namespace dwso::tui {

struct Picker {
    // Change folder: the downloads that move, taken when it opened. Nothing: Switch folder.
    std::optional<Selection> moved{};
    // The id of the folder under the cursor, so that a list that changes does not change what Enter picks.
    std::string highlight{};
    Scroll scroll{};
};

void stepPicker(Picker& picker, const Snapshot& snapshot, Step step);
// Over what is there, in the middle of `room`. `shown` is the id of the folder that is shown, which has a mark.
void drawPicker(ftxui::Screen& screen, Picker& picker, const Snapshot& snapshot, std::string_view shown,
                const Area& room, std::vector<Hit>& hits);

}  // namespace dwso::tui

#endif  // DWSO_TUI_PICKER_H_
