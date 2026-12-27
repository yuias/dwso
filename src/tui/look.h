#ifndef DWSO_TUI_LOOK_H_
#define DWSO_TUI_LOOK_H_

#include <ftxui/dom/elements.hpp>

#include "model/task.h"

// The one palette of the terminal interface. It has only the colours of the terminal itself and no background colour,
// so that it can be read on a dark and on a light scheme. Emphasis is by inverting.

namespace dwso::look {

ftxui::Element muted(ftxui::Element element);
ftxui::Element error(ftxui::Element element);
// The title of a pane; `keys` when the pane has them.
ftxui::Element title(ftxui::Element element, bool keys);
// The row under the cursor; `keys` when its pane has them.
ftxui::Element cursor(ftxui::Element element, bool keys);
// The word for a status.
ftxui::Element status(ftxui::Element element, DownloadStatus status);

}  // namespace dwso::look

#endif  // DWSO_TUI_LOOK_H_
