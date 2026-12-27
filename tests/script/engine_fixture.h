#ifndef DWSO_TESTS_SCRIPT_ENGINE_FIXTURE_H_
#define DWSO_TESTS_SCRIPT_ENGINE_FIXTURE_H_

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "base/file.h"
#include "model/task.h"
#include "script/engine.h"
#include "support/temp_dir.h"

// A ScriptEngine whose scripts and log lines the test sees. The options are changed before the first load().

namespace dwso::testing {

struct ScriptFixture {
    void write(std::string_view name, std::string_view source) const {
        std::ofstream(options.directory / pathFromText(name), std::ios::binary) << source;
    }

    ScriptEngine& scripts() {
        if (!engine) {
            auto made = ScriptEngine::create(options);
            REQUIRE(made);
            engine = std::move(*made);
        }
        return *engine;
    }

    std::expected<void, Error> load() { return scripts().load(); }

    bool logged(LogLevel level, const std::string& message) const {
        return std::ranges::contains(lines, std::pair(level, message));
    }

    // What the scripts have logged, as `<file>: <message>`.
    std::vector<std::string> said() const {
        constexpr std::string_view kPrefix = "[Script] ";
        std::vector<std::string> found;
        for (const auto& [level, message] : lines) {
            if (message.starts_with(kPrefix)) found.push_back(message.substr(kPrefix.size()));
        }
        return found;
    }

    TempDir temp;
    std::vector<std::pair<LogLevel, std::string>> lines;
    // A small stack, so that the thread of the test is large enough for the machine.
    ScriptOptions options{
            .directory = temp.path(),
            .limits = {.stack_bytes = 256 * 1024},
            .log = [this](LogLevel level, std::string message) { lines.emplace_back(level, std::move(message)); }};
    std::unique_ptr<ScriptEngine> engine;
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SCRIPT_ENGINE_FIXTURE_H_
