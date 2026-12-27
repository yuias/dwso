// `script list`, `script test` and `script reload` without a daemon, on a config directory with scripts.

#include "cli/script_commands.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

#include "base/file.h"
#include "cli/arguments.h"
#include "cli/engine_fixture.h"

namespace dwso {
namespace {

using namespace std::chrono_literals;

struct Home : testing::CliHome {
    void script(const std::string& name, std::string_view source) const {
        std::filesystem::create_directory(directory.path() / "scripts");
        std::ofstream(directory.path() / "scripts" / name, std::ios::binary) << source;
    }

    int run(const Command& command) {
        const CommandResult result = runScriptCommand(
                command,
                {.config_dir = directory, .default_directory = pathText(temp.path()), .log = log, .now = clock});
        output = result.output;
        errors = result.errors;
        return result.code;
    }

    int test(const std::string& name, const std::string& event = "beforeRequest") {
        return run(command::ScriptTest{.name = name, .event = event, .url = "http://host.test/f"});
    }

    // The clock stands still unless a test sets it, so that no script runs out of time.
    MonotonicClock clock = [] { return std::chrono::steady_clock::time_point(); };
};

TEST_CASE("script list names each script with its switch, and only the enabled ones on request") {
    Home home;
    home.config.scripts.files["b.js"] = false;
    home.write();
    home.script("a.js", "");
    home.script("b.js", "");

    CHECK(home.run(command::ScriptList{}) == 0);
    CHECK(home.output == "Scripts (2 total)\n\n✓ enabled  a.js\n✗ disabled b.js\n");
    CHECK(home.run(command::ScriptList{.enabled_only = true, .json = true}) == 0);
    CHECK(home.output == "[\n  {\n    \"name\": \"a.js\",\n    \"enabled\": true\n  }\n]\n");
}

TEST_CASE("script list without a scripts directory is empty, and creates none") {
    Home home;
    home.write();

    CHECK(home.run(command::ScriptList{}) == 0);

    CHECK(home.output == "Scripts (0 total)\n\n");
    CHECK_FALSE(std::filesystem::exists(home.directory.path() / "scripts"));
}

TEST_CASE("script list with scripts switched off says so, and gives an empty array as JSON") {
    Home home;
    home.config.scripts.enabled = false;
    home.write();
    home.script("a.js", "");

    CHECK(home.run(command::ScriptList{}) == 0);
    CHECK(home.output == "Scripts are globally disabled\n");
    CHECK(home.run(command::ScriptList{.json = true}) == 0);
    CHECK(home.output == "[]\n");
}

TEST_CASE("script test shows the request as the handlers leave it, with its credentials masked") {
    Home home;
    home.write();
    home.script("a.js", R"(dwso.on('beforeRequest', function (e) {
        e.url = 'http://user:SECRET@other.test/f';
        e.userAgent = 'agent';
        e.headers['Cookie'] = 'sid=SECRET';
        e.headers['Referer'] = 'http://host.test/';
    });)");

    CHECK(home.test("a.js") == 0);

    CHECK(home.output ==
          "Testing script: a.js\nEvent: beforeRequest\nURL: http://host.test/f\n\n"
          "Execution result: Continue\n\nModified context:\n  URL: http://<redacted>@other.test/f\n"
          "  User-Agent: agent\n  Headers:\n    Cookie: <redacted>\n    Referer: http://host.test/\n");
    CHECK(home.errors.empty());
}

TEST_CASE("script test of a handler that throws ends with 1 and the reason") {
    Home home;
    home.write();
    home.script("a.js", "dwso.on('beforeRequest', function () { throw new Error('broken'); });");

    CHECK(home.test("a.js") == 1);

    CHECK(home.errors.starts_with("Error: a.js: "));
    CHECK(home.errors.contains("broken"));
    CHECK_FALSE(home.output.contains("Execution result"));
}

TEST_CASE("script test of a handler that does not end ends with 1 after the time limit") {
    Home home;
    home.write();
    home.script("a.js", "dwso.on('beforeRequest', function () { for (;;) {} });");
    home.clock = [time = std::chrono::steady_clock::time_point()]() mutable { return time += 1s; };

    CHECK(home.test("a.js") == 1);

    CHECK(home.errors == "Error: a.js: ran longer than 30 s\n");
}

TEST_CASE("script test of a file that does not load ends with 1") {
    Home home;
    home.write();
    home.script("a.js", "dwso.on('nothing', function () {});");

    CHECK(home.test("a.js") == 1);

    CHECK(home.errors == "Error: Failed to load script a.js: Invalid event name: nothing\n");
}

TEST_CASE("script test of another event loads the script and says that it is not run") {
    Home home;
    home.write();
    home.script("a.js", "dwso.log('loaded');");

    CHECK(home.test("a.js", "error_occurred") == 0);

    CHECK(home.output ==
          "Testing script: a.js\nEvent: error\nURL: http://host.test/f\n\n"
          "Note: Only 'beforeRequest' event is currently supported for testing\n");
    CHECK(home.logged().contains("[Script] a.js: loaded"));
}

TEST_CASE("script test refuses a name with a path, a script that is not there and an unknown event") {
    Home home;
    home.write();
    home.script("a.js", "");

    CHECK(home.test("../a.js") == 3);
    CHECK(home.errors == "Error: invalid script name: \"../a.js\"\n");
    CHECK(home.test("b.js") == 2);
    CHECK(home.errors == "Error: Script not found: b.js\n");
    CHECK(home.test("a.js", "bogus") == 3);
    CHECK(home.errors ==
          "Error: Invalid event: bogus. Valid events: beforeRequest, headersReceived, authRequired, completed, "
          "errorOccurred, progress\n");
}

TEST_CASE("script reload without a daemon says that there is nothing to reload") {
    Home home;
    home.write();

    CHECK(home.run(command::ScriptReload{}) == 0);

    CHECK(home.output.starts_with("No dwso daemon is running; there is nothing to reload.\n"));
}

}  // namespace
}  // namespace dwso
