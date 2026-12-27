#include "log/app_log.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"
#include "log/log_reader.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using std::string_literals::operator""s;

Timestamp at(std::string_view text) {
    const auto time = parseTimestamp(text);
    REQUIRE(time);
    return *time;
}

std::vector<std::string> linesOf(const std::filesystem::path& file) {
    const std::string text = testing::readFile(file);
    std::vector<std::string> lines;
    size_t start = 0;
    for (size_t end = 0; (end = text.find('\n', start)) != std::string::npos; start = end + 1) {
        lines.push_back(text.substr(start, end - start));
    }
    CHECK(start == text.size());  // the last line has its line feed too
    return lines;
}

// A log in a directory with a Japanese name that does not exist yet, at a time and in a time zone that the test sets,
// so that nothing depends on those of the machine.
struct Fixture {
    testing::TempDir temp;
    std::filesystem::path logs = temp.file(u8"ログ");
    Timestamp time = at("2026-03-04T10:00:00Z");
    std::chrono::minutes offset = std::chrono::hours(9);

    AppLog log(bool verbose = false, std::function<void(std::string_view)> on_write = {}) {
        return AppLog(
                logs, verbose, [this] { return time; }, std::move(on_write),
                [this](Timestamp) { return std::chrono::seconds(offset); });
    }
};

TEST_CASE("A line has the local time with its offset, the level and the message") {
    Fixture fixture;
    fixture.time = at("2026-03-04T10:00:00.5Z");
    fixture.log().write(LogSeverity::Info, "hello フォルダー");

    const auto lines = linesOf(fixture.logs / "app-2026-03-04.jsonl");
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == R"({"time":"2026-03-04T19:00:00.500+09:00","level":"INFO","msg":"hello フォルダー"})");
    const auto parsed = parseLogLine(lines[0]);
    REQUIRE(parsed);
    CHECK(parsed->time == fixture.time);
    CHECK(parsed->level == LogSeverity::Info);
    CHECK(parsed->message == "hello フォルダー");
}

TEST_CASE("A message with characters that JSON does not take as they are stays one line") {
    Fixture fixture;
    fixture.log().write(LogSeverity::Error, "quote \" back \\ {} and\r\nnewline\t\x01\x1F\0 bad \xFF end"s);

    const auto lines = linesOf(fixture.logs / "app-2026-03-04.jsonl");
    REQUIRE(lines.size() == 1);
    const auto parsed = parseLogLine(lines[0]);
    REQUIRE(parsed);
    CHECK(parsed->level == LogSeverity::Error);
    CHECK(parsed->message == "quote \" back \\ {} and\r\nnewline\t\x01\x1F\0 bad \uFFFD end"s);
}

TEST_CASE("Info and above are written, and everything when verbose") {
    for (const bool verbose : {false, true}) {
        Fixture fixture;
        AppLog log = fixture.log(verbose);
        log.write(LogSeverity::Trace, "t");
        log.write(LogSeverity::Debug, "d");
        log.write(LogSeverity::Info, "i");
        log.write(LogSeverity::Warn, "w");
        log.write(LogSeverity::Error, "e");

        std::string levels;
        for (const std::string& line : linesOf(fixture.logs / "app-2026-03-04.jsonl")) {
            const auto parsed = parseLogLine(line);
            REQUIRE(parsed);
            levels += logSeverityName(parsed->level);
            levels += ' ';
        }
        CHECK(levels == (verbose ? "TRACE DEBUG INFO WARN ERROR " : "INFO WARN ERROR "));
    }
}

TEST_CASE("The file changes at local midnight, while the date in UTC stays") {
    Fixture fixture;
    AppLog log = fixture.log();
    fixture.time = at("2026-03-04T14:59:00Z");  // 23:59 on the 4th
    log.write(LogSeverity::Info, "before midnight");
    fixture.time = at("2026-03-04T15:01:00Z");  // 00:01 on the 5th
    log.write(LogSeverity::Info, "after midnight");
    log.write(LogSeverity::Info, "after midnight again");

    CHECK(linesOf(fixture.logs / "app-2026-03-04.jsonl").size() == 1);
    const auto second = linesOf(fixture.logs / "app-2026-03-05.jsonl");
    REQUIRE(second.size() == 2);
    CHECK(parseLogLine(second[0])->message == "after midnight");
    const auto current = currentLogFile(fixture.logs);
    REQUIRE(current);
    CHECK(*current == fixture.logs / "app-2026-03-05.jsonl");
}

TEST_CASE("Behind UTC the offset is negative and the date can be the day before") {
    Fixture fixture;
    fixture.time = at("2026-03-05T02:00:00Z");
    fixture.offset = -(std::chrono::hours(5) + std::chrono::minutes(30));
    fixture.log().write(LogSeverity::Info, "x");

    const auto lines = linesOf(fixture.logs / "app-2026-03-04.jsonl");
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == R"({"time":"2026-03-04T20:30:00-05:30","level":"INFO","msg":"x"})");
    CHECK(parseLogLine(lines[0])->time == fixture.time);
}

TEST_CASE("A log uses the time zone of the system") {
    const testing::TempDir temp;
    const Timestamp time = at("2026-03-04T23:30:00Z");
    AppLog(temp.path(), false, [time] { return time; }).write(LogSeverity::Info, "x");

    const std::string name = std::format("app-{:%F}.jsonl", std::chrono::sys_days(localDate(time)));
    const auto lines = linesOf(temp.path() / name);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0].starts_with(std::format(R"({{"time":"{:%F}T)", std::chrono::sys_days(localDate(time)))));
    CHECK(parseLogLine(lines[0])->time == time);
}

TEST_CASE("Nothing is created before the first line that is written") {
    Fixture fixture;
    AppLog log = fixture.log();
    CHECK_FALSE(std::filesystem::exists(fixture.logs));
    log.write(LogSeverity::Debug, "below the level");
    CHECK_FALSE(std::filesystem::exists(fixture.logs));
    log.write(LogSeverity::Info, "first");
    CHECK(std::filesystem::exists(fixture.logs / "app-2026-03-04.jsonl"));
    CHECK_FALSE(log.openError());
}

TEST_CASE("A directory that cannot be made is reported once, and nothing is written") {
    Fixture fixture;
    std::ofstream(fixture.logs) << "a file";
    int writes = 0;
    AppLog log = fixture.log(false, [&writes](std::string_view) { ++writes; });
    CHECK_FALSE(log.openError());

    log.write(LogSeverity::Info, "first");
    const auto error = log.openError();
    REQUIRE(error);
    CHECK(error->starts_with("create "));
    log.write(LogSeverity::Error, "second");
    CHECK_FALSE(log.openError());

    CHECK(writes == 0);
    CHECK(testing::readFile(fixture.logs) == "a file");
}

TEST_CASE("Each message is one write of one whole line") {
    Fixture fixture;
    std::vector<std::string> writes;
    AppLog log = fixture.log(false, [&writes](std::string_view data) { writes.emplace_back(data); });
    log.write(LogSeverity::Info, "one\ntwo");
    log.write(LogSeverity::Warn, std::string(20'000, 'x'));

    REQUIRE(writes.size() == 2);
    for (const std::string& write : writes) {
        CHECK(write.find('\n') == write.size() - 1);
        CHECK(parseLogLine(std::string_view(write).substr(0, write.size() - 1)));
    }
    CHECK(testing::readFile(fixture.logs / "app-2026-03-04.jsonl") == writes[0] + writes[1]);
}

// As two processes of one config directory have them.
TEST_CASE("Two logs of one directory both add to the file") {
    Fixture fixture;
    AppLog first = fixture.log();
    AppLog second = fixture.log();
    first.write(LogSeverity::Info, "first");
    second.write(LogSeverity::Info, "second");
    first.write(LogSeverity::Info, "third");

    const auto lines = linesOf(fixture.logs / "app-2026-03-04.jsonl");
    REQUIRE(lines.size() == 3);
    CHECK(parseLogLine(lines[0])->message == "first");
    CHECK(parseLogLine(lines[1])->message == "second");
    CHECK(parseLogLine(lines[2])->message == "third");
}

TEST_CASE("An exception while a line is written does not leave the log") {
    Fixture fixture;
    AppLog log = fixture.log(false, [](std::string_view) { throw std::runtime_error("refused"); });
    CHECK_NOTHROW(log.write(LogSeverity::Info, "first"));
    CHECK_NOTHROW(log.write(LogSeverity::Info, "second"));
}

}  // namespace
}  // namespace dwso
