#include "support/process.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "base/file.h"
#include "support/temp_dir.h"

namespace dwso::testing {
namespace {

// The program of support/child.cpp in the mode `arguments` begins with.
ProcessOptions child(const std::vector<std::wstring>& arguments) {
    const std::filesystem::path program(u8"" DWSO_TEST_CHILD);
    return {.program = program,
            .arguments = arguments,
            .working_directory = program.parent_path(),
            .environment = currentEnvironment()};
}

TEST_CASE("A process gets its input, and both outputs and the exit code come back") {
    const std::string input = std::string(100'000, 'a') + "\r\n\x1A" + std::string(1, '\0');
    Process process(child({L"copy", L"7"}));
    process.writeInput(input);
    process.closeInput();
    CHECK(process.wait() == 7u);
    CHECK(process.output() == input);
    CHECK(process.errorOutput() == "copied");
}

TEST_CASE("A process gets its arguments, working directory and environment as they are given") {
    const TempDir temp;
    const std::vector<std::wstring> arguments = {L"report",     L"plain",  L"with spaces",
                                                 L"\"quoted\"", L"back\\", L"back\\\\ and \\\"both\\\\\"",
                                                 L"",           L"日本"};
    ProcessOptions options = child(arguments);
    options.environment[L"dwso_example"] = L"value";
    options.environment[L"DWSO_EXAMPLE"] = L"other";  // the same name
    options.working_directory = temp.path();
    Process process(options);
    CHECK(process.wait() == 0u);

    std::string expected;
    for (size_t i = 1; i < arguments.size(); ++i) expected += pathText(arguments[i]) + "\n";
    expected += pathText(temp.path()) + "\nother\n";
    CHECK(process.output() == expected);
}

TEST_CASE("A process that runs too long is ended with what it started") {
    // The process that `parent` starts holds the output too, so the output ends only when both have ended.
    ProcessOptions options = child({L"parent"});
    options.limit = std::chrono::seconds(2);
    const auto start = std::chrono::steady_clock::now();
    Process process(options);
    CHECK(process.waitForOutput("staying"));
    CHECK_FALSE(process.waitForOutput("never written"));
    CHECK_FALSE(process.wait());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
}

TEST_CASE("Destroying a process ends it") {
    const auto start = std::chrono::steady_clock::now();
    {
        Process process(child({L"stay"}));
        CHECK(process.waitForOutput("staying"));
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(20));
}

TEST_CASE("A program that cannot be started is an error") {
    ProcessOptions options = child({});
    options.program += L".none";
    CHECK_THROWS_AS(Process(options), std::system_error);
}

}  // namespace
}  // namespace dwso::testing
