#ifndef DWSO_CLI_WINDOW_MODE_H_
#define DWSO_CLI_WINDOW_MODE_H_

#include "cli/front_end.h"

// `dwso` without a command: the window on the engine of one config directory, which also serves its control pipe.

namespace dwso {

using WindowModeContext = FrontEndContext;

// Returns when the window has been closed and the queue saved, with the exit code. Errors are told before it returns.
// With DWSO_GUI_EXIT_AFTER_FRAMES set, as the tests set it, the window is not shown: with 1 it closes after its first
// frame, and with more it stays until a client of the pipe asks it to end, because a hidden window gets no other frame.
int runWindow(WindowModeContext context);

}  // namespace dwso

#endif  // DWSO_CLI_WINDOW_MODE_H_
