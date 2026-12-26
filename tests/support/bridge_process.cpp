#include "support/bridge_process.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/paths.h"
#include "base/utf.h"
#include "model/pipe_name.h"
#include "support/process.h"
#include "support/temp_dir.h"

namespace dwso::testing {
namespace {

bool isVariableOfDwso(const std::wstring& name) {
    return name.size() >= 5 && CompareStringOrdinal(name.c_str(), 5, L"DWSO_", 5, TRUE) == CSTR_EQUAL;
}

bool isBelow(const std::filesystem::path& path, const std::filesystem::path& directory) {
    const auto clean = cleanAbsolutePath(path);
    const auto parent = cleanAbsolutePath(directory);
    if (!clean || !parent) return false;
    const std::wstring& text = clean->native();
    const std::wstring& start = parent->native();
    const auto length = static_cast<int>(start.size());
    return text.size() > start.size() && text[start.size()] == L'\\' &&
           CompareStringOrdinal(text.c_str(), length, start.c_str(), length, TRUE) == CSTR_EQUAL;
}

}  // namespace

std::filesystem::path bridgeWorkRoot() {
    std::filesystem::path root(u8"" DWSO_TEST_BUILD_DIR);
    root.make_preferred();
    root /= "test-work";
    std::filesystem::create_directories(root);
    return root;
}

void checkBridgeEnvironment(const Environment& environment, const std::filesystem::path& work) {
    const auto refuse = [](const char* why) { throw std::invalid_argument(why); };
    for (const auto& [name, value] : environment) {
        if (!isVariableOfDwso(name)) continue;
        const auto is = [&name](const wchar_t* other) {
            return CompareStringOrdinal(name.c_str(), -1, other, -1, TRUE) == CSTR_EQUAL;
        };
        if (is(L"DWSO_PIPE")) {
            const std::string pipe = toUtf8(std::u16string(value.begin(), value.end()));
            if (validatePipeName(pipe) && !pipe.starts_with(R"(\\.\pipe\dwso-test-)")) {
                refuse("DWSO_PIPE does not name a pipe of a test");
            }
        } else if (!is(L"DWSO_CONFIG_DIR") && !is(L"DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE")) {
            refuse("a variable of dwso that the tests do not set");
        }
    }

    const auto found = environment.find(L"DWSO_CONFIG_DIR");
    if (found == environment.end()) refuse("DWSO_CONFIG_DIR is not set");
    const std::filesystem::path config(found->second);
    if (!isBelow(work, std::filesystem::path(u8"" DWSO_TEST_BUILD_DIR))) {
        refuse("the work directory is not in the build directory");
    }
    if (!config.is_absolute() || !isBelow(config, work)) refuse("DWSO_CONFIG_DIR is not below the work directory");
    // Near this length a bridge may not find the directory, and would look for another one.
    if (config.native().size() >= 248) refuse("DWSO_CONFIG_DIR is too long");
    std::error_code ignored;
    if (!std::filesystem::is_directory(config, ignored)) refuse("DWSO_CONFIG_DIR is not an existing directory");
}

Environment bridgeEnvironment(const TempDir& work, const std::filesystem::path& config, const Environment& variables) {
    Environment environment = currentEnvironment();
    std::erase_if(environment, [](const auto& variable) { return isVariableOfDwso(variable.first); });
    for (const auto& [name, value] : variables) environment[name] = value;
    environment[L"DWSO_CONFIG_DIR"] = config.native();
    checkBridgeEnvironment(environment, work.path());
    return environment;
}

std::unique_ptr<Process> startBridge(const std::filesystem::path& program, const TempDir& work,
                                     const std::filesystem::path& config, const Environment& variables) {
    return std::make_unique<Process>(ProcessOptions{.program = program,
                                                    .arguments = {},
                                                    .working_directory = work.path(),
                                                    .environment = bridgeEnvironment(work, config, variables)});
}

std::string frame(std::string_view payload) {
    std::string result;
    for (int shift = 0; shift < 32; shift += 8) result += static_cast<char>(payload.size() >> shift & 0xFF);
    result += payload;
    return result;
}

std::optional<std::vector<std::string>> splitFrames(std::string_view output) {
    std::vector<std::string> payloads;
    while (!output.empty()) {
        if (output.size() < 4) return std::nullopt;
        size_t length = 0;
        for (size_t i = 4; i > 0; --i) length = length << 8 | static_cast<unsigned char>(output[i - 1]);
        output.remove_prefix(4);
        if (output.size() < length) return std::nullopt;
        payloads.emplace_back(output.substr(0, length));
        output.remove_prefix(length);
    }
    return payloads;
}

BridgeRun runBridge(const std::filesystem::path& program, const TempDir& work, const std::filesystem::path& config,
                    std::string_view input, const Environment& variables) {
    const auto bridge = startBridge(program, work, config, variables);
    bridge->writeInput(input);
    bridge->closeInput();
    const auto code = bridge->wait();
    return {.code = code, .answers = splitFrames(bridge->output()), .errors = bridge->errorOutput()};
}

}  // namespace dwso::testing
