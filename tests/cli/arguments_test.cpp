#include "cli/arguments.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <iostream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace dwso {
namespace {

using Words = std::vector<std::string>;

// The words of a command line without spaces inside them.
Words split(std::string_view line) {
    std::istringstream stream{std::string(line)};
    Words words;
    for (std::string word; stream >> word;) words.push_back(word);
    return words;
}

Arguments parsed(const Words& words) {
    auto result = parseArguments(words);
    if (!result) FAIL("code " << result.error().code << ": " << result.error().error << result.error().output);
    return std::move(*result);
}

Arguments parsed(std::string_view line) { return parsed(split(line)); }

ParseExit exitOf(const Words& words) {
    const auto result = parseArguments(words);
    REQUIRE_FALSE(result);
    return result.error();
}

ParseExit exitOf(std::string_view line) { return exitOf(split(line)); }

template <class T>
T commandOf(const Words& words) {
    const Arguments arguments = parsed(words);
    REQUIRE(arguments.command);
    REQUIRE(std::holds_alternative<T>(*arguments.command));
    return std::get<T>(*arguments.command);
}

template <class T>
T commandOf(std::string_view line) {
    return commandOf<T>(split(line));
}

std::string loggedOf(const Words& words) { return loggedArguments(parsed(words)); }

struct CommandCase {
    std::string_view valid;
    std::string_view invalid;  // a usage error
};

// Each command with a command line that is accepted and one that is a usage error.
constexpr std::array<CommandCase, 50> kCommandCases = {{
        {"", "--no-such-flag"},
        {"add https://example.com/f", "add"},
        {"list --json --status paused --folder f", "list extra"},
        {"start abc --wait", "start"},
        {"pause abc", "pause"},
        {"remove abc", "remove"},
        {"status abc --json --show-secrets", "status"},
        {"config get download.max_concurrent", "config get"},
        {"config set download.max_concurrent 3", "config set k"},
        {"config show --json", "config show extra"},
        {"logs --level info -n 20", "logs -n -1"},
        {"history --today --folder f --json", "history extra"},
        {"stats --folder f --json", "stats extra"},
        {"debug manager-state --json", "debug manager-state extra"},
        {"debug folder-slots --json", "debug folder-slots extra"},
        {"debug task abc --json", "debug task"},
        {"debug validate-config", "debug validate-config extra"},
        {"debug check-queue --json", "debug check-queue extra"},
        {"script list --enabled-only --json", "script list extra"},
        {"script enable a.js", "script enable"},
        {"script disable a.js", "script disable"},
        {"script test a.js --event beforeRequest --url https://example.com", "script test a.js --event beforeRequest"},
        {"script reload", "script reload extra"},
        {"folder list --json", "folder list extra"},
        {"folder create f --path dl --auto-start", "folder create f"},
        {"folder show f --json", "folder show"},
        {"folder config f --set max_concurrent=5", "folder config f"},
        {"folder delete f", "folder delete"},
        {"start-all --folder f", "start-all extra"},
        {"pause-all --folder f", "pause-all extra"},
        {"wait abc --timeout 5 --json", "wait abc --timeout -1"},
        {"clear --status completed,error --folder f", "clear"},
        {"batch-add urls.txt --folder f --no-expand", "batch-add"},
        {"modify abc --header X-A:b --remove-header X-B", "modify abc"},
        {"priority abc --set 255", "priority abc --set 256"},
        {"move abc --to-top", "move abc --to-top --to-bottom"},
        {"export queue --output q.json", "export queue"},
        {"export config --output c.toml", "export config"},
        {"import queue --input q.json", "import queue"},
        {"import config --input c.toml --default-folder replace", "import config"},
        {"test generate-tasks --count 3 --folder f", "test generate-tasks --count x"},
        {"test reset-queue", "test reset-queue extra"},
        {"test reset-config --default-folder keep", "test reset-config extra"},
        {"bridge install --extension-id abc --extension-id def --bridge-path b.exe", "bridge install"},
        {"bridge uninstall", "bridge uninstall extra"},
        {"bridge status", "bridge status extra"},
        {"daemon ping", "daemon ping extra"},
        {"daemon status --json", "daemon status extra"},
        {"daemon stop", "daemon stop extra"},
        {"help add", "help no-such-command"},
}};

TEST_CASE("Each command has a command line that is accepted and one that is a usage error") {
    std::set<size_t> commands;
    for (const auto& [valid, invalid] : kCommandCases) {
        INFO("valid: " << valid << "; invalid: " << invalid);
        const auto accepted = parseArguments(split(valid));
        if (valid.starts_with("help")) {
            CHECK(accepted.error().code == 0);
        } else {
            REQUIRE(accepted);
            CHECK(accepted->command.has_value() == !valid.empty());
            if (accepted->command) commands.insert(accepted->command->index());
        }
        const ParseExit refused = exitOf(invalid);
        CHECK(refused.code == 2);
        CHECK(refused.output.empty());
        CHECK(refused.error.starts_with("error: "));
        CHECK(refused.error.contains("\nUsage: dwso"));
        CHECK(refused.error.ends_with("For more information, try '--help'.\n"));
    }
    CHECK(commands.size() == std::variant_size_v<Command>);  // no command is without a case
}

TEST_CASE("The values of a command line arrive in its command") {
    const auto add = commandOf<command::Add>(Words{"add", "https://example.com/日本 x", "--folder", "画像",
                                                   "--referrer", "https://r.example/", "--header", "A: 1",
                                                   "--header=B: \"2\"", "--immediate", "-q", "--no-expand"});
    CHECK(add.url == "https://example.com/日本 x");
    CHECK(add.folder == "画像");
    CHECK(add.referrer == "https://r.example/");
    CHECK(add.headers == Words{"A: 1", "B: \"2\""});
    CHECK(add.immediate);
    CHECK(add.quiet);
    CHECK_FALSE(add.json);
    CHECK(add.no_expand);

    const auto modify = commandOf<command::Modify>("modify abc --clear-referrer --remove-header A --remove-header B");
    CHECK(modify.id == "abc");
    CHECK(modify.clear_referrer);
    CHECK_FALSE(modify.referrer);
    CHECK(modify.headers.empty());
    CHECK(modify.remove_headers == Words{"A", "B"});

    const auto move = commandOf<command::Move>("move abc --before def");
    CHECK(move.before == "def");
    CHECK_FALSE(move.to_top);
    CHECK_FALSE(move.folder);

    CHECK(commandOf<command::Wait>("wait abc --timeout +5").timeout == 5);
    CHECK_FALSE(commandOf<command::Wait>("wait abc").timeout);
    CHECK(commandOf<command::Priority>("priority abc --set 0").set == 0);
    CHECK(commandOf<command::Logs>("logs -f --lines=5").lines == 5);
    CHECK(commandOf<command::Logs>("logs -fn 7").follow);
    CHECK_FALSE(commandOf<command::Logs>("logs").lines);
    CHECK(commandOf<command::TestGenerateTasks>("test generate-tasks --count 1000").count == 1000);
    CHECK(commandOf<command::BridgeInstall>("bridge install --extension-id a --extension-id b").extension_ids ==
          Words{"a", "b"});
}

TEST_CASE("An empty URL and an empty value of a setting arrive") {
    CHECK(commandOf<command::Add>(Words{"add", ""}).url.empty());
    CHECK(commandOf<command::ConfigSet>(Words{"config", "set", "download.parallel_folder_count", ""}).value.empty());
}

TEST_CASE("Invalid input is no usage error and arrives as typed") {
    CHECK(commandOf<command::Pause>("pause not-a-uuid").id == "not-a-uuid");
    CHECK(commandOf<command::Add>(Words{"add", "u", "--header", "no colon"}).headers == Words{"no colon"});
    CHECK(commandOf<command::List>("list --status frozen").status == "frozen");
    CHECK(commandOf<command::Logs>("logs --level loud").level == "loud");
    CHECK(commandOf<command::ImportConfig>("import config --input c --default-folder nonsense").default_folder ==
          "nonsense");
    CHECK(commandOf<command::TestResetConfig>("test reset-config --default-folder nonsense").default_folder ==
          "nonsense");
    const auto move = commandOf<command::Move>("move abc");
    CHECK_FALSE((move.to_top || move.to_bottom || move.before || move.folder));
}

TEST_CASE("The default folder is kept unless the command line says otherwise") {
    CHECK(commandOf<command::ImportConfig>("import config --input c.toml").default_folder == "keep");
    CHECK(commandOf<command::TestResetConfig>("test reset-config").default_folder == "keep");
    CHECK(exitOf("import config --input c.toml --default-folder").code == 2);
}

TEST_CASE("A command line that does not fit is a usage error") {
    for (const std::string_view line : {
                 "config",
                 "folder",
                 "daemon",
                 "debug",
                 "config frob",
                 "frob",
                 "--gui",
                 "--tui --headless",
                 "--tui list --headless",
                 "list --version",
                 "list -V",
                 "add u -q --json",
                 "modify abc --referrer x --clear-referrer",
                 "move abc --to-top --folder f",
                 "move abc --before d --to-bottom",
                 "priority abc",
                 "priority abc --set -1",
                 "logs -n x",
                 "logs -n5",
                 "logs -n 18446744073709551616",
                 "wait abc --timeout 1.5",
                 "test generate-tasks",
                 "add -- u",
                 "add u --header=-x",
                 "config set k -x",
                 "list --config",
                 "list --status a --status b",
         }) {
        INFO(line);
        CHECK(exitOf(line).code == 2);
    }
}

TEST_CASE("A usage error names the command with its whole path") {
    CHECK(exitOf("config set k").error.contains("\nUsage: dwso config set "));
    CHECK(exitOf("add").error.contains("\nUsage: dwso add "));
    CHECK(exitOf("config").error.contains("'dwso config' requires a subcommand"));
    CHECK(exitOf("modify abc").error.contains("--remove-header"));
}

TEST_CASE("The value given to an unknown option is not repeated") {
    const ParseExit refused = exitOf(Words{"add", "u", "--hedaer=Cookie: SECRET"});
    CHECK(refused.code == 2);
    CHECK(refused.error.contains("--hedaer"));
    CHECK_FALSE(refused.error.contains("SECRET"));
}

TEST_CASE("The config directory is taken before, between and after the commands, and the innermost wins") {
    CHECK(parsed("--config D config set k v").global.config == "D");
    CHECK(parsed("config --config D set k v").global.config == "D");
    CHECK(parsed("config set k v --config D").global.config == "D");
    CHECK(parsed("--config=D config set k v").global.config == "D");
    CHECK(parsed("config set k v --config=D").global.config == "D");
    CHECK(parsed("--config A config set k v --config B").global.config == "B");
    CHECK(parsed("--config A config --config B set k v").global.config == "B");
    CHECK(parsed("--config D").global.config == "D");
    CHECK_FALSE(parsed("list").global.config);
    CHECK(exitOf("--config A --config B list").code == 2);
}

TEST_CASE("An empty config directory is a usage error wherever it is") {
    for (const Words& words : {Words{"--config", "", "list"}, Words{"list", "--config", ""}, Words{"--config=", "list"},
                               Words{"--config", "", "list", "--config", "D"}}) {
        const ParseExit refused = exitOf(words);
        CHECK(refused.code == 2);
        CHECK(refused.error.contains("must not be empty"));
    }
}

TEST_CASE("The global flags work before and after the command") {
    const Arguments none = parsed("-v --headless");
    CHECK(none.global.verbose);
    CHECK(none.global.headless);
    CHECK_FALSE(none.command);

    const Arguments after = parsed("list -v");
    CHECK(after.global.verbose);
    CHECK(after.command);
    CHECK(parsed("--verbose list").global.verbose);
    CHECK(parsed("-v list -v").global.verbose);
    CHECK(parsed("--tui").global.tui);
    CHECK(parsed("list --headless").global.headless);
    CHECK_FALSE(parsed("list").global.verbose);
}

TEST_CASE("The version is asked for with -V or --version before a command") {
    for (const std::string_view line : {"-V", "--version", "--version list"}) {
        const ParseExit version = exitOf(line);
        CHECK(version.code == 0);
        // The commit is that of the build.
        CHECK(version.output.starts_with("dwso 0.1.0 ("));
        CHECK(version.output.ends_with(")\n"));
        CHECK(version.error.empty());
    }
}

TEST_CASE("The help names the window, the terminal interface and the daemon") {
    const ParseExit help = exitOf("--help");
    CHECK(help.code == 0);
    CHECK(help.error.empty());
    CHECK(help.output.substr(0, help.output.find('\n')).contains("opens the window, which this version does not have"));
    CHECK(help.output.contains("--tui"));
    CHECK(help.output.contains("--headless"));
    CHECK_FALSE(help.output.contains("--gui"));
    CHECK(help.output.contains("batch-add"));
    CHECK(exitOf("-h").output == help.output);
    CHECK(exitOf("help").output == help.output);
}

TEST_CASE("The help of a command is given by help and by its own flag") {
    const ParseExit add = exitOf("help add");
    CHECK(add.code == 0);
    CHECK(add.output.contains("Usage: dwso add "));
    CHECK(add.output.contains("Add a new download"));
    CHECK(add.output.contains("--no-expand"));
    CHECK(exitOf("add --help").output == add.output);
    CHECK(exitOf("add -h").output == add.output);
    CHECK(exitOf("add u --bad-value-after -h").code == 2);

    const ParseExit set = exitOf("help config set");
    CHECK(set.output.contains("Usage: dwso config set "));
    CHECK(exitOf("config help set").output == set.output);
    CHECK(exitOf("config set --help").output == set.output);
    CHECK(exitOf("config --help").output.contains("show"));
}

TEST_CASE("Parsing prints nothing") {
    std::ostringstream out;
    std::ostringstream err;
    std::streambuf* const old_out = std::cout.rdbuf(out.rdbuf());
    std::streambuf* const old_err = std::cerr.rdbuf(err.rdbuf());
    for (const std::string_view line : {"--help", "--version", "add --help", "help list", "add", "--no-such-flag"}) {
        static_cast<void>(parseArguments(split(line)));
    }
    std::cout.rdbuf(old_out);
    std::cerr.rdbuf(old_err);
    CHECK(out.str().empty());
    CHECK(err.str().empty());
}

TEST_CASE("The logged URL of add has no user, query or fragment") {
    CHECK(loggedOf({"add", "https://user:SECRET@example.com:8080/a?token=SECRET#SECRET"}) ==
          "add url=https://example.com:8080/a");
}

TEST_CASE("The logged text of a URL without a scheme is none of it") {
    CHECK(loggedOf({"add", "user:SECRET@example.com/a"}) == "add url=<invalid URL>");
}

TEST_CASE("The logged header is its name, and nothing of a text without a name") {
    CHECK(loggedOf({"add", "https://example.com/a", "--header", "Cookie: sid=SECRET", "--header", "SECRET", "--header",
                    "Bearer SECRET: x"}) ==
          "add url=https://example.com/a header=Cookie: <redacted> header=<redacted> header=<redacted>");
}

TEST_CASE("The logged referrer is hidden whole") {
    CHECK(loggedOf({"add", "https://example.com/a", "--referrer", "https://example.org/SECRET-PATH"}) ==
          "add url=https://example.com/a referrer=<redacted>");
}

TEST_CASE("The logged modify has no value of a header, also behind a name to remove") {
    CHECK(loggedOf({"modify", "0b7e5c52-4a0e-4f7a-9d2b-3c1f9a6e8d10", "--header", "Cookie: SECRET", "--referrer",
                    "SECRET", "--remove-header", "X-A", "--remove-header", "Cookie: SECRET"}) ==
          "modify id=0b7e5c52-4a0e-4f7a-9d2b-3c1f9a6e8d10 referrer=<redacted> header=Cookie: <redacted> "
          "remove-header=X-A remove-header=<redacted>");
}

TEST_CASE("The logged config set has no value") {
    CHECK(loggedOf({"config", "set", "download.referrer.custom", "https://example.org/SECRET"}) ==
          "config set key=download.referrer.custom value=<redacted>");
}

TEST_CASE("The logged folder config has no value") {
    CHECK(loggedOf({"folder", "config", "videos", "--set", "user_agent=SECRET"}) ==
          "folder config folder=videos set=user_agent=<redacted>");
    CHECK(loggedOf({"folder", "config", "videos", "--set", "SECRET"}) == "folder config folder=videos set=<redacted>");
}

TEST_CASE("The logged script test has the URL without its query") {
    CHECK(loggedOf({"script", "test", "a.js", "--event", "beforeRequest", "--url", "https://example.com/?k=SECRET"}) ==
          "script test url=https://example.com/ name=a.js event=beforeRequest");
}

TEST_CASE("A text that is typed in the place of an id is not logged") {
    CHECK(loggedOf({"status", "https://user:SECRET@example.com/", "--json"}) == "status id=<invalid id> json");
}

TEST_CASE("The logged line names the config directory, and the mode without a command") {
    CHECK(loggedOf({"--config", "dir", "-v", "--headless"}) == "headless config=dir");
    CHECK(loggedOf({"--tui"}) == "tui");
    CHECK(loggedOf({}) == "window");
}

}  // namespace
}  // namespace dwso
