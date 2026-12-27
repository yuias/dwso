#include <windows.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "apps/daemon_setup.h"
#include "support/bridge_process.h"
#include "support/dwso_process.h"
#include "support/pipe_server.h"
#include "support/temp_dir.h"

// dwso.exe: how it starts, its window, which is never shown, its terminal interface, which gets no console, and what of
// its command line reaches the log.

namespace dwso {
namespace {

namespace fs = std::filesystem;

// The config directory of one test with a config.toml whose downloads stay in the directory of the test.
struct Setup {
    testing::TempDir work{testing::bridgeWorkRoot()};
    fs::path config = work.file(u8"config-設定");
    std::string pipe = testing::testPipeName();

    Setup() {
        fs::create_directory(config);
        std::ofstream(config / "config.toml") << "[download]\ndefault_directory = 'downloads'\n";
    }

    testing::DwsoOptions options(std::vector<std::wstring> arguments) const {
        return {.program = fs::path(u8"" DWSO_PROGRAM), .config = config, .pipe = pipe, .arguments = arguments};
    }

    testing::DwsoRun run(std::vector<std::wstring> arguments) const {
        return testing::runDwso(options(std::move(arguments)));
    }

    // The lines of the application log, of whatever day.
    std::vector<std::string> logLines() const {
        std::vector<std::string> lines;
        std::error_code missing;
        for (const auto& entry : fs::directory_iterator(config / "logs", missing)) {
            std::ifstream file(entry.path());
            for (std::string line; std::getline(file, line);) lines.push_back(line);
        }
        return lines;
    }

    // Whether a line of the log has exactly this message.
    bool logged(std::string_view message) const {
        const std::string field = "\"msg\":\"" + std::string(message) + "\"";
        return std::ranges::any_of(logLines(), [&field](const std::string& line) { return line.contains(field); });
    }
};

TEST_CASE("dwso is not started outside the rules of the tests") {
    const Setup setup;
    const testing::TempDir elsewhere;  // not in the build directory
    std::ofstream(elsewhere.file(u8"config.toml")) << "";
    const fs::path without_file = setup.work.file(u8"without");
    fs::create_directory(without_file);
    // A program that does not exist: a start that the check let through would fail in another way.
    const testing::DwsoOptions allowed{
            .program = setup.work.path() / "none.exe", .config = setup.config, .pipe = setup.pipe};
    const auto refused = [&allowed](auto change) {
        testing::DwsoOptions options = allowed;
        change(options);
        CHECK_THROWS_AS(testing::startDwso(options), std::invalid_argument);
    };

    for (const fs::path& config : {fs::path(), fs::path("config-設定"), elsewhere.path(), testing::bridgeWorkRoot(),
                                   setup.config / ".." / "..", without_file, setup.work.file(u8"missing")}) {
        INFO("config " << config.string());
        refused([&](testing::DwsoOptions& options) { options.config = config; });
    }
    for (const std::string& pipe :
         {std::string(), std::string(R"(\\.\pipe\dwso-0123456789abcdef)"), std::string(R"(\\.\PIPE\other)")}) {
        INFO("pipe " << pipe);
        refused([&](testing::DwsoOptions& options) { options.pipe = pipe; });
    }
    for (const std::vector<std::wstring>& arguments :
         std::vector<std::vector<std::wstring>>{{L"bridge", L"status"},
                                                {L"-v", L"bridge", L"uninstall"},
                                                {L"help", L"bridge"},
                                                {L"list", L"--config", L"x"},
                                                {L"list", L"--config=x"}}) {
        refused([&](testing::DwsoOptions& options) { options.arguments = arguments; });
    }
    refused([](testing::DwsoOptions& options) { options.gui_frames = 0; });
    // The same with nothing changed gets as far as the program that is not there.
    CHECK_THROWS_AS(testing::startDwso(allowed), std::system_error);
}

TEST_CASE("The variables of dwso and of proxies of the test process do not reach dwso") {
    const Setup setup;
    REQUIRE(SetEnvironmentVariableW(L"DWSO_CONFIG_DIR", L"somewhere else"));
    REQUIRE(SetEnvironmentVariableW(L"dwso_other", L"1"));
    REQUIRE(SetEnvironmentVariableW(L"http_proxy", L"http://127.0.0.1:9"));
    REQUIRE(SetEnvironmentVariableW(L"HTTPS_PROXY", L"http://127.0.0.1:9"));
    const testing::Environment environment = testing::dwsoEnvironment(setup.options({}));
    CHECK_FALSE(environment.contains(L"DWSO_CONFIG_DIR"));
    CHECK_FALSE(environment.contains(L"DWSO_OTHER"));
    CHECK_FALSE(environment.contains(L"HTTP_PROXY"));
    CHECK_FALSE(environment.contains(L"HTTPS_PROXY"));
    CHECK(environment.at(L"NO_PROXY") == L"127.0.0.1");
    CHECK(environment.at(L"DWSO_GUI_EXIT_AFTER_FRAMES") == L"1");
}

TEST_CASE("The version names the program and the commit, and creates nothing") {
    const Setup setup;
    const testing::DwsoRun run = setup.run({L"--version"});
    CHECK(run.code == 0u);
    CHECK(run.output.starts_with("dwso " DWSO_VERSION " ("));
    CHECK(run.output.ends_with(")\n"));
    CHECK(run.errors.empty());
    CHECK_FALSE(fs::exists(setup.config / "logs"));
}

TEST_CASE("dwso without arguments draws the first frame of its window and ends with 0") {
    const Setup setup;

    const testing::DwsoRun run = setup.run({});

    INFO(run.errors);
    CHECK(run.code == 0u);
    CHECK(setup.logged("console detached"));
    CHECK(setup.logged("first frame drawn"));
}

TEST_CASE("A window that ended has written what it is opened with next time") {
    const Setup setup;

    const testing::DwsoRun run = setup.run({});

    INFO(run.errors);
    CHECK(run.code == 0u);
    CHECK(fs::exists(setup.config / "gui-state.json"));
}

TEST_CASE("A second dwso beside a daemon ends with 4 without a window") {
    const testing::DaemonSetup setup;
    const auto daemon = setup.startDaemon();

    const testing::DwsoRun second = setup.run({});

    CHECK(second.code == 4u);
    CHECK(second.errors.contains("dwso is already running (pid "));
    CHECK_FALSE(setup.logged().contains("first frame drawn"));
    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 0u);
}

TEST_CASE("A broken file ends dwso with 1 and its name, before any window exists") {
    const std::string file = GENERATE("config.toml", "queue.json");
    const Setup setup;
    std::ofstream(setup.config / file) << "{ not valid";

    const testing::DwsoRun run = setup.run({L"-v"});

    CHECK(run.code == 1u);
    CHECK(run.errors.contains(file));
    CHECK_FALSE(setup.logged("console detached"));
    CHECK_FALSE(setup.logged("first frame drawn"));
}

TEST_CASE("A window that stays answers on its pipe, and closes and saves on a shutdown request") {
    const testing::DaemonSetup setup;
    testing::DwsoOptions options = setup.options({});
    options.gui_frames = 2;
    const auto window = testing::startDwso(options);
    window->closeInput();
    // It prints nothing. The line is written once the window exists and the pipe is served.
    REQUIRE(testing::waitUntil([&setup] { return setup.logged().contains("first frame drawn"); }));
    setup.add("http://127.0.0.1:9/file.bin");

    setup.ask<response::Ok>(request::Shutdown{});

    CHECK(window->wait() == 0u);
    CHECK(window->errorOutput().empty());
    CHECK(setup.queue().size() == 1);
    CHECK(setup.logged().contains("window closed"));
}

TEST_CASE("dwso --tui draws its first frame and ends with 0") {
    const Setup setup;

    const testing::DwsoRun run = setup.run({L"--tui"});

    INFO(run.errors);
    CHECK(run.code == 0u);
    CHECK(setup.logged("first frame drawn"));
}

TEST_CASE("A terminal interface that stays answers on its pipe, and ends and saves on a shutdown request") {
    const testing::DaemonSetup setup;
    testing::DwsoOptions options = setup.options({L"--tui"});
    options.gui_frames = 2;
    const auto tui = testing::startDwso(options);
    tui->closeInput();
    // It prints nothing. The line is written once the first frame is drawn, and the pipe is served by then.
    REQUIRE(testing::waitUntil([&setup] { return setup.logged().contains("first frame drawn"); }));
    setup.add("http://127.0.0.1:9/file.bin");

    setup.ask<response::Ok>(request::Shutdown{});

    CHECK(tui->wait() == 0u);
    CHECK(tui->errorOutput().empty());
    CHECK(setup.queue().size() == 1);
    CHECK(setup.logged().contains("terminal interface closed"));
}

TEST_CASE("A second dwso --tui beside a daemon ends with 4") {
    const testing::DaemonSetup setup;
    const auto daemon = setup.startDaemon();

    const testing::DwsoRun second = setup.run({L"--tui"});

    CHECK(second.code == 4u);
    CHECK(second.errors.contains("dwso is already running (pid "));
    CHECK_FALSE(setup.logged().contains("first frame drawn"));
    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 0u);
}

TEST_CASE("A broken file ends dwso --tui with 1 and its name, before a frame is drawn") {
    const std::string file = GENERATE("config.toml", "queue.json");
    const Setup setup;
    std::ofstream(setup.config / file) << "{ not valid";

    const testing::DwsoRun run = setup.run({L"--tui"});

    CHECK(run.code == 1u);
    CHECK(run.errors.contains(file));
    CHECK_FALSE(setup.logged("first frame drawn"));
}

TEST_CASE("Arguments with Japanese and quotes arrive as they are typed") {
    const Setup setup;
    const testing::DwsoRun run = setup.run({L"help", L"ダウン \"ロード\"\\"});
    CHECK(run.code == 2u);
    CHECK(run.errors.contains("unrecognized subcommand 'ダウン \"ロード\"\\'"));
}

TEST_CASE("A start writes one line into the log, with the command and without its arguments") {
    const Setup setup;
    setup.run({L"config", L"get", L"download.user_agent"});
    const std::vector<std::string> lines = setup.logLines();
    REQUIRE(lines.size() == 1);
    CHECK(lines.front().contains(R"x("level":"INFO","msg":"starting dwso )x" DWSO_VERSION R"x( (config get)")x"));
}

TEST_CASE("With -v the log has the arguments without the credentials in them") {
    const Setup setup;
    setup.run({L"-v", L"add", L"https://user:SECRET@example.com/f?token=SECRET#SECRET", L"--header",
               L"Cookie: sid=SECRET", L"--referrer", L"https://example.org/SECRET-PATH"});
    const std::vector<std::string> lines = setup.logLines();
    const auto traced = std::ranges::find_if(lines, [](const std::string& line) {
        return line.contains(R"("level":"TRACE","msg":"CLI arguments: add )");
    });
    REQUIRE(traced != lines.end());
    CHECK(traced->contains("url=https://example.com/f "));
    CHECK(traced->contains("header=Cookie: <redacted>"));
    CHECK(traced->contains("referrer=<redacted>"));
    for (const std::string& line : lines) CHECK_FALSE(line.contains("SECRET"));
}

TEST_CASE("A logs directory that is a file gives a warning, and the program goes on") {
    const Setup setup;
    std::ofstream(setup.config / "logs") << "not a directory";
    const testing::DwsoRun run = setup.run({L"daemon", L"ping"});
    CHECK(run.code == 5u);
    CHECK(run.errors.starts_with("Warning: file logging is off: "));
    // What the command says follows the warning.
    CHECK(run.errors.ends_with("\nError: dwso is not running\n"));
}

}  // namespace
}  // namespace dwso
