// `logs`, `history` and `stats`, called in this process. The clock, the time zone, the end of `logs -f`, the new lines
// of a log and a closed output are those of the test.

#include "cli/log_commands.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/file.h"
#include "base/time.h"
#include "base/uuid.h"
#include "cli/arguments.h"
#include "cli/engine_fixture.h"
#include "model/completion_log.h"
#include "model/task.h"

namespace dwso {
namespace {

using testing::queuedTask;
using testing::readFile;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

Timestamp at(std::string_view text) { return parseTimestamp(text).value(); }

// Nine hours ahead of UTC, as in Japan.
std::chrono::year_month_day japaneseDate(Timestamp time) {
    return std::chrono::year_month_day(std::chrono::floor<std::chrono::days>(time + 9h));
}

struct Home : testing::CliHome {
    int run(const Command& command) {
        output.clear();
        errors.clear();
        return runLogCommand(command, {.config_dir = directory,
                                       .default_directory = pathText(temp.path() / "downloads"),
                                       .log = log,
                                       .out =
                                               [this](std::string_view text) {
                                                   output += text;
                                                   return !closed || !closed(text);
                                               },
                                       .err = [this](std::string_view text) { errors += text; },
                                       .wait = wait,
                                       .clock = [this] { return time; },
                                       .local_date = japaneseDate});
    }

    // Adds to the end of a file of the log directory.
    void append(std::string_view name, std::string_view text) const {
        fs::create_directory(directory.logsDir());
        std::ofstream(directory.logsDir() / name, std::ios::binary | std::ios::app) << text;
    }

    // Whether the reader has closed before this write.
    std::function<bool(std::string_view)> closed{};
    std::function<bool()> wait = [] { return true; };
    Timestamp time = at("2025-01-01T20:00:00Z");  // 2 January in Japan
};

std::string logLine(std::string_view level, std::string_view message) {
    return std::string(R"({"time":"2025-01-01T00:00:00Z","level":")") + std::string(level) + R"(","msg":")" +
           std::string(message) + "\"}\n";
}

std::string completion(const std::string& filename, const std::string& folder, std::optional<Timestamp> completed,
                       const std::string& status = "completed") {
    return encodeCompleted({.id = Uuid::random(),
                            .url = "http://host.test/" + filename,
                            .filename = filename,
                            .folder_id = folder,
                            .completed_at = completed,
                            .status = status}) +
           "\n";
}

TEST_CASE("logs without a log gives 1 and creates nothing") {
    Home home;

    CHECK(home.run(command::Logs{}) == 1);
    CHECK(home.output.empty());
    CHECK(home.errors == "Error: Log file not found in " + pathText(home.directory.logsDir()) + "\n");
    CHECK_FALSE(fs::exists(home.directory.logsDir()));
    CHECK_FALSE(fs::exists(home.directory.configFile()));
}

TEST_CASE("logs shows the last lines of the level asked for and writes nothing") {
    Home home;
    const std::string lines = logLine("WARN", "one") + logLine("INFO", "two") + logLine("ERROR", "three") +
                              "not a log line\n" + logLine("WARN", "four");
    home.append("app-2025-01-01.jsonl", lines);

    CHECK(home.run(command::Logs{.level = "warn", .lines = 3}) == 0);
    CHECK(home.output == logLine("ERROR", "three") + "not a log line\n" + logLine("WARN", "four"));
    CHECK(home.errors == "(3 lines shown)\n");
    CHECK(readFile(home.directory.logsDir() / "app-2025-01-01.jsonl") == lines);
    CHECK_FALSE(fs::exists(home.directory.configFile()));
}

TEST_CASE("logs refuses a level that is none, also with -f, before it looks for the log") {
    Home home;

    CHECK(home.run(command::Logs{.level = "loud"}) == 3);
    CHECK(home.errors == "Error: unknown log level \"loud\"\n");
    CHECK(home.run(command::Logs{.follow = true, .level = "loud"}) == 3);
}

TEST_CASE("logs -f shows the new lines, goes on to the next day and ends with 0 when asked to") {
    Home home;
    home.append("app-2025-01-01.jsonl", logLine("ERROR", "old"));
    int looks = 0;
    home.wait = [&] {
        ++looks;
        if (looks == 1) home.append("app-2025-01-01.jsonl", logLine("INFO", "hidden") + logLine("WARN", "shown"));
        if (looks == 2) home.append("app-2025-01-02.jsonl", logLine("ERROR", "next day"));
        return looks == 3;
    };

    CHECK(home.run(command::Logs{.follow = true, .level = "warn"}) == 0);
    CHECK(home.output ==
          "Following log file (Ctrl+C to stop)...\n" + logLine("WARN", "shown") + logLine("ERROR", "next day"));
    CHECK(looks == 3);
}

TEST_CASE("logs -f ends with 0 when its reader closes") {
    Home home;
    home.append("app-2025-01-01.jsonl", "");
    int looks = 0;
    home.wait = [&] {
        ++looks;
        home.append("app-2025-01-01.jsonl", logLine("INFO", "first") + logLine("INFO", "second"));
        return false;
    };
    home.closed = [](std::string_view text) { return text.contains("first"); };

    CHECK(home.run(command::Logs{.follow = true}) == 0);
    CHECK_FALSE(home.output.contains("second"));
    CHECK(home.errors.empty());
    CHECK(looks == 1);
}

TEST_CASE("history --json without an entry is an empty list") {
    Home home;
    home.write();

    CHECK(home.run(command::History{.json = true}) == 0);
    CHECK(home.output == "[]\n");
}

TEST_CASE("history --today shows the entries of the local day from the file of that day") {
    Home home;
    home.write();
    // The day in Japan began at 15:00 of the UTC day before.
    home.append("completed-20250102.jsonl", completion("after-midnight", "a", at("2025-01-01T19:00:00Z")) +
                                                    completion("yesterday", "a", at("2025-01-01T14:00:00Z")) +
                                                    completion("no-time", "a", std::nullopt, "error"));
    home.append("completed-20250101.jsonl", completion("in-an-older-file", "a", home.time));

    CHECK(home.run(command::History{.today = true}) == 0);
    CHECK(home.output == "Completion History (1 entries)\n\n✓ after-midnight [a] N/A\n");
    CHECK(home.run(command::History{}) == 0);
    CHECK(home.output.starts_with("Completion History (4 entries)\n"));
}

TEST_CASE("history takes a folder by its name, and the key of one that is gone") {
    Home home;
    home.write();
    home.append("completed-20250101.jsonl", completion("named", "b", home.time) + completion("gone", "c", home.time) +
                                                    completion("other", "a", home.time));

    CHECK(home.run(command::History{.folder = "other"}) == 0);
    CHECK(home.output == "Completion History (1 entries)\n\n✓ named [b] N/A\n");
    CHECK(home.run(command::History{.folder = "c"}) == 0);
    CHECK(home.output == "Completion History (1 entries)\n\n✓ gone [c] N/A\n");
}

TEST_CASE("A line of the completion log that cannot be read is left out") {
    Home home;
    home.write();
    home.append("completed-20250101.jsonl", "not json\n\n" + completion("read", "a", home.time));

    CHECK(home.run(command::History{}) == 0);
    CHECK(home.output == "Completion History (1 entries)\n\n✓ read [a] N/A\n");
    CHECK(home.logged().contains("failed to parse completion entry in completed-20250101.jsonl"));
}

TEST_CASE("stats --folder counts the queue and the history of that folder") {
    Home home;
    DownloadTask running = queuedTask("b", DownloadStatus::Downloading);
    running.size = 2048;
    running.downloaded = 1024;
    home.write({queuedTask("a"), running});
    home.append("completed-20250101.jsonl", completion("x", "b", home.time, "error") + completion("y", "a", home.time));

    CHECK(home.run(command::Stats{.folder = "other", .json = true}) == 0);
    CHECK(home.output.contains(R"("total": 1,
    "pending": 0,
    "downloading": 1,
    "paused": 0,)"));
    CHECK(home.output.contains(R"("total": 2048,
    "downloaded": 1024)"));
    CHECK(home.output.contains(R"("completed": 0,
    "errors": 1,)"));
}

}  // namespace
}  // namespace dwso
