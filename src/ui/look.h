#ifndef DWSO_UI_LOOK_H_
#define DWSO_UI_LOOK_H_

#include "model/config.h"
#include "ui/look_tokens.h"
#include "ui/text_layout.h"

namespace dwso {

// Widths that the mock writes in `ch`, the width of a zero. They do not follow the size of the font.
inline constexpr float kChWidth = 6.5F;
inline constexpr float kPercentWidth = 5 * kChWidth;

// What everything that is drawn is drawn with.
struct Look {
    bool dark = true;
    tokens::Palette palette{};
    tokens::Sizes sizes{};
    // `small` is a macro of the Windows headers.
    TextStyle body{};
    TextStyle small_text{};
    TextStyle strong{};
    TextStyle title{};
    TextStyle log{};
};

// system_dark is what Windows has, which counts when the settings name no theme.
Look makeLook(const Gui& gui, bool system_dark);

}  // namespace dwso

#endif  // DWSO_UI_LOOK_H_
