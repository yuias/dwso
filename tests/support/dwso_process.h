#ifndef DWSO_TESTS_SUPPORT_DWSO_PROCESS_H_
#define DWSO_TESTS_SUPPORT_DWSO_PROCESS_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "support/process.h"

// Starting dwso.exe. A dwso that is started without these rules can read and change the files of the user, or send what
// a test gives it to the dwso that the user runs, or register itself with the browser. Tests start it through these
// functions only.

namespace dwso::testing {

struct DwsoOptions {
    std::filesystem::path program;
    std::filesystem::path config;           // given as --config
    std::string pipe;                       // DWSO_PIPE
    std::vector<std::wstring> arguments{};  // after those
    // DWSO_GUI_EXIT_AFTER_FRAMES, set for every start, so that no test can show a window: 1 ends a window after its
    // first frame, 2 keeps it until it is told to end.
    int gui_frames = 1;
    std::chrono::milliseconds limit = std::chrono::seconds(30);
};

// The environment of this process without its variables of dwso and of proxies, with DWSO_PIPE, NO_PROXY and the frames
// after which a window ends.
Environment dwsoEnvironment(const DwsoOptions& options);

// Throws std::invalid_argument unless: the config directory lies in test-work of the build and holds a config.toml, so
// that no default of the user is used; DWSO_PIPE is a name of testPipeName, or one that no pipe can have; and the
// arguments name no other config directory and do not contain `bridge`, which changes the registry; and the frames of
// a window are 1 or 2.
void checkDwsoStart(const DwsoOptions& options);

// Checks as above, then starts the program in the parent of the config directory.
std::unique_ptr<Process> startDwso(const DwsoOptions& options);

struct DwsoRun {
    std::optional<uint32_t> code;  // empty when the limit ended it
    std::string output;
    std::string errors;
};

// Starts it as above, closes its input and waits for its end.
DwsoRun runDwso(const DwsoOptions& options);

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SUPPORT_DWSO_PROCESS_H_
