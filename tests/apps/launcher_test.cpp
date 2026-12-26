#include <windows.h>

#include <wil/resource.h>

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "base/file.h"
#include "support/process.h"
#include "support/temp_dir.h"

// dwsow, with a program of the test in the place of dwso.exe. It is started only beside one: without it, dwsow shows a
// message box.

namespace dwso {
namespace {

namespace fs = std::filesystem;

// A directory with a name outside ASCII that holds dwsow.exe and the stand-in as dwso.exe.
struct Installation {
    testing::TempDir directory;

    Installation() {
        fs::copy_file(fs::path(u8"" DWSO_LAUNCHER), launcher());
        fs::copy_file(fs::path(u8"" DWSO_RECORD_ARGUMENTS), directory.file(u8"dwso.exe"));
    }

    fs::path launcher() const { return directory.file(u8"dwsow.exe"); }

    testing::ProcessOptions options() const {
        REQUIRE(fs::is_regular_file(directory.file(u8"dwso.exe")));
        return {.program = launcher(),
                .arguments = {},
                .working_directory = directory.path(),
                .environment = testing::currentEnvironment()};
    }

    // What the stand-in recorded.
    std::string record() const {
        const auto text = readFile(directory.file(u8"record.txt"));
        REQUIRE(text);
        return *text;
    }

    // The stand-in, which dwsow has started and which stays until release().
    wil::unique_handle standIn() const {
        const auto pid = readFile(directory.file(u8"pid.txt"));
        REQUIRE(pid);
        wil::unique_handle process(OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(std::stoul(*pid))));
        REQUIRE(process);
        return process;
    }

    void release() const { std::ofstream(directory.file(u8"go")) << "go"; }

    // The command line that dwsow gives the program, with `arguments` after its name.
    std::string commandLine(std::string_view arguments) const {
        std::string line = "\"" + pathText(directory.file(u8"dwso.exe")) + "\"";
        if (!arguments.empty()) line += " " + std::string(arguments);
        return line;
    }
};

TEST_CASE("dwsow starts the dwso beside it with its arguments and ends while it runs") {
    const Installation installation;
    testing::ProcessOptions options = installation.options();
    const std::vector<std::wstring> arguments = {L"plain",  L"with spaces", L"\"quoted\"", L"trailing\\",
                                                 L"a\"b c", LR"(C d\\" e)", L"日本語",     L""};
    options.arguments = arguments;
    testing::Process process(options);
    process.writeInput("from standard input\n");
    process.closeInput();
    CHECK(process.waitForExit() == 0u);
    REQUIRE(process.waitForOutput("waiting\n"));

    std::string expected;
    for (const std::wstring& argument : arguments) expected += pathText(argument) + "\n";
    CHECK(installation.record().starts_with(expected + installation.commandLine("")));

    // The stand-in still runs, although dwsow has ended.
    const wil::unique_handle stand_in = installation.standIn();
    CHECK(WaitForSingleObject(stand_in.get(), 0) == WAIT_TIMEOUT);
    installation.release();
    CHECK(process.waitForOutput("released\n"));
    // Until it has ended, its program cannot be removed with the directory.
    CHECK(WaitForSingleObject(stand_in.get(), 30'000) == WAIT_OBJECT_0);
    // Its standard input, output and error are those that dwsow got.
    CHECK(process.output() == "from standard input\n" + installation.record() + "waiting\nreleased\n");
    CHECK(process.wait() == 0u);
    CHECK(process.errorOutput() == "to standard error\n");
}

TEST_CASE("dwsow passes the command line on as it was written") {
    // Split and quoted again, none of these would stay as they are.
    for (const std::wstring& arguments : {std::wstring(LR"(a""b  "c d"e   f^ %PATH% "g\\" 日本  )"),
                                          std::wstring(LR"("unclosed \" quote)"), std::wstring()}) {
        const Installation installation;
        testing::ProcessOptions options = installation.options();
        options.raw_arguments = arguments;
        testing::Process process(options);
        process.closeInput();
        CHECK(process.waitForExit() == 0u);
        REQUIRE(process.waitForOutput("waiting\n"));
        const wil::unique_handle stand_in = installation.standIn();
        installation.release();
        CHECK(process.waitForOutput("released\n"));
        CHECK(WaitForSingleObject(stand_in.get(), 30'000) == WAIT_OBJECT_0);
        CHECK(installation.record().ends_with(installation.commandLine(pathText(arguments)) + "\n"));
    }
}

}  // namespace
}  // namespace dwso
