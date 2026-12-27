#include "support/dwso_process.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>

#include "base/utf.h"
#include "model/pipe_name.h"
#include "support/bridge_process.h"
#include "support/process.h"

namespace dwso::testing {

Environment dwsoEnvironment(const DwsoOptions& options) {
    constexpr std::array<const wchar_t*, 4> kProxies = {L"HTTP_PROXY", L"HTTPS_PROXY", L"ALL_PROXY", L"NO_PROXY"};
    Environment environment = currentEnvironment();
    std::erase_if(environment, [](const auto& variable) { return isVariableOfDwso(variable.first); });
    for (const wchar_t* name : kProxies) environment.erase(name);
    environment[L"NO_PROXY"] = L"127.0.0.1";
    const std::u16string pipe = toUtf16(options.pipe);
    environment[L"DWSO_PIPE"] = std::wstring(pipe.begin(), pipe.end());
    environment[L"DWSO_GUI_EXIT_AFTER_FRAMES"] = std::to_wstring(options.gui_frames);
    return environment;
}

void checkDwsoStart(const DwsoOptions& options) {
    const auto refuse = [](const char* why) { throw std::invalid_argument(why); };
    const std::filesystem::path& config = options.config;
    if (!config.is_absolute() || !isBelow(config, bridgeWorkRoot())) refuse("the config directory is not in test-work");
    // Near this length dwso may not find the directory, and would look for another one.
    if (config.native().size() >= 248) refuse("the path of the config directory is too long");
    std::error_code ignored;
    if (!std::filesystem::is_regular_file(config / "config.toml", ignored)) refuse("there is no prepared config.toml");

    // An empty value counts as none, and a valid name could be that of any dwso.
    if (options.pipe.empty() ||
        (validatePipeName(options.pipe) && !options.pipe.starts_with(R"(\\.\pipe\dwso-test-)"))) {
        refuse("DWSO_PIPE does not name a pipe of a test");
    }

    if (options.gui_frames != 1 && options.gui_frames != 2) refuse("the frames of a window are 1 or 2");

    for (const std::wstring& argument : options.arguments) {
        if (argument == L"bridge") refuse("bridge changes the registry");
        // The innermost --config wins, over the one that is given here.
        if (argument.starts_with(L"--conf")) refuse("another config directory");
    }
}

std::unique_ptr<Process> startDwso(const DwsoOptions& options) {
    checkDwsoStart(options);
    std::vector<std::wstring> arguments = {L"--config", options.config.native()};
    arguments.insert(arguments.end(), options.arguments.begin(), options.arguments.end());
    return std::make_unique<Process>(ProcessOptions{.program = options.program,
                                                    .arguments = std::move(arguments),
                                                    .working_directory = options.config.parent_path(),
                                                    .environment = dwsoEnvironment(options),
                                                    .limit = options.limit});
}

DwsoRun runDwso(const DwsoOptions& options) {
    const auto dwso = startDwso(options);
    dwso->closeInput();
    const auto code = dwso->wait();
    return {.code = code, .output = dwso->output(), .errors = dwso->errorOutput()};
}

}  // namespace dwso::testing
