#ifndef DWSO_TESTS_SUPPORT_BRIDGE_PROCESS_H_
#define DWSO_TESTS_SUPPORT_BRIDGE_PROCESS_H_

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "support/process.h"
#include "support/temp_dir.h"

// Starting a bridge. A bridge has no --config: without an existing directory in DWSO_CONFIG_DIR
// it takes the config directory of the user, and would send what a test gives it to the dwso that the user runs. Tests
// start a bridge through these functions only.

namespace dwso::testing {

// The directory of the build under which the work directories of these tests lie. Created by the call.
std::filesystem::path bridgeWorkRoot();

// Whether `name` is a variable of dwso, and whether `path` lies in `directory`, as the checks below and those of
// dwso_process.h ask it.
bool isVariableOfDwso(const std::wstring& name);
bool isBelow(const std::filesystem::path& path, const std::filesystem::path& directory);

// Throws std::invalid_argument unless DWSO_CONFIG_DIR of `environment` is an existing directory below `work`, which
// lies in the build directory, and the other variables of dwso cannot lead to another dwso: only
// DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE, and DWSO_PIPE with a name of testPipeName or one that is invalid.
void checkBridgeEnvironment(const Environment& environment, const std::filesystem::path& work);

// The environment of this process without its variables of dwso, with DWSO_CONFIG_DIR set to `config` and with
// `variables`. Checked as above.
Environment bridgeEnvironment(const TempDir& work, const std::filesystem::path& config,
                              const Environment& variables = {});

// Starts `program` with that environment in `work`. The directories must stay until the process has ended.
std::unique_ptr<Process> startBridge(const std::filesystem::path& program, const TempDir& work,
                                     const std::filesystem::path& config, const Environment& variables = {});

// `payload` with its length before it.
std::string frame(std::string_view payload);

// The payloads of the frames that `output` consists of. Empty when it holds anything else.
std::optional<std::vector<std::string>> splitFrames(std::string_view output);

struct BridgeRun {
    std::optional<uint32_t> code;
    std::optional<std::vector<std::string>> answers;
    std::string errors;
};

// Starts a bridge as above, gives it `input`, closes its input and waits for its end.
BridgeRun runBridge(const std::filesystem::path& program, const TempDir& work, const std::filesystem::path& config,
                    std::string_view input, const Environment& variables = {});

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SUPPORT_BRIDGE_PROCESS_H_
