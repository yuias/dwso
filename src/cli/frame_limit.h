#ifndef DWSO_CLI_FRAME_LIMIT_H_
#define DWSO_CLI_FRAME_LIMIT_H_

#include <cstdint>
#include <expected>
#include <optional>

#include "base/error.h"

namespace dwso {

// How many frames a front end that shows nothing draws, from DWSO_GUI_EXIT_AFTER_FRAMES; nothing without the variable,
// when it is shown. The tests set it for every start of dwso, so that none of them shows a window or uses a console.
std::expected<std::optional<uint32_t>, Error> frameLimit();

}  // namespace dwso

#endif  // DWSO_CLI_FRAME_LIMIT_H_
