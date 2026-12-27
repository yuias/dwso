#ifndef DWSO_CLI_TUI_MODE_H_
#define DWSO_CLI_TUI_MODE_H_

#include "cli/front_end.h"

// `dwso --tui`: the terminal interface on the engine of one config directory, which also serves its control pipe.

namespace dwso {

using TuiModeContext = FrontEndContext;

// Returns when the terminal interface has ended and the queue is saved, with the exit code. The console is as it was
// before an error is told. With DWSO_GUI_EXIT_AFTER_FRAMES set, as the tests set it, no console is used: with 1 it ends
// after its first frame, and with more it stays until a client of the pipe asks it to end.
int runTui(TuiModeContext context);

}  // namespace dwso

#endif  // DWSO_CLI_TUI_MODE_H_
