#include "log/log_reader.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"
#include "log/app_log.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using Lines = std::vector<std::string>;

void write(const std::filesystem::path& file, std::string_view text) { std::ofstream(file, std::ios::binary) << text; }

void append(const std::filesystem::path& file, std::string_view text) {
    std::ofstream(file, std::ios::binary | std::ios::app) << text;
}

TEST_CASE("The current log is the application log with the latest date") {
    const testing::TempDir temp;
    const std::filesystem::path logs = temp.file(u8"ログ");
    const auto current = [&logs] {
        const auto file = currentLogFile(logs);
        REQUIRE(file);
        return *file;
    };
    CHECK_FALSE(current());  // no directory
    std::filesystem::create_directory(logs);
    CHECK_FALSE(current());  // an empty one

    for (const std::string_view name : {"app-2026-03-04.jsonl", "app-2026-03-05.jsonl", "app-2026-03-03.jsonl",
                                        "zz-other.jsonl", "app-2026-04-01.txt"}) {
        write(logs / name, "");
    }
    std::filesystem::create_directory(logs / "app-2026-12-31.jsonl");
    CHECK(current() == logs / "app-2026-03-05.jsonl");
}

TEST_CASE("A line with fractions of a second and other keys is read") {
    const auto parsed =
            parseLogLine(R"({"time":"2026-01-02T03:04:05.123456789Z","level":"WARN","msg":"x","k":1,"g":{"a":"b"}})");
    REQUIRE(parsed);
    CHECK(parsed->time == *parseTimestamp("2026-01-02T03:04:05Z") + std::chrono::nanoseconds(123'456'789));
    CHECK(parsed->level == LogSeverity::Warn);
    CHECK(parsed->message == "x");
}

TEST_CASE("Other texts are no log line") {
    for (const std::string_view text : {
                 "",
                 "plain text",
                 "[1]",
                 "null",
                 R"({"level":"INFO","msg":"x"})",
                 R"({"time":"2026-03-04T10:11:12Z","level":"LOUD","msg":"x"})",
                 R"({"time":"2026-03-04T10:11:12Z","level":"INFO"})",
                 R"({"time":"yesterday","level":"INFO","msg":"x"})",
                 R"({"time":"2026-03-04T10:11:12Z","level":"INFO","msg":"x"} trailing)",
                 R"({"time":"2026-03-04T10:11:12Z","level":"INFO","msg":"x","k":tru})",
         }) {
        INFO(text);
        CHECK_FALSE(parseLogLine(text));
    }
}

TEST_CASE("A level is named in any case") {
    using enum LogSeverity;
    CHECK(parseLogSeverity("trace") == Trace);
    CHECK(parseLogSeverity("TRACE") == Trace);
    CHECK(parseLogSeverity("debug") == Debug);
    CHECK(parseLogSeverity("Info") == Info);
    CHECK(parseLogSeverity(" warn ") == Warn);
    CHECK(parseLogSeverity("warning") == Warn);
    CHECK(parseLogSeverity("ERROR") == Error);
    CHECK_FALSE(parseLogSeverity("loud"));
    CHECK(Trace < Debug);
    CHECK(Warn < Error);
}

TEST_CASE("The level filter keeps the lines that do not parse, and the count applies after it") {
    const std::string text =
            "{\"time\":\"2025-01-01T00:00:00Z\",\"level\":\"DEBUG\",\"msg\":\"d\"}\n"
            "{\"time\":\"2025-01-01T00:00:00Z\",\"level\":\"INFO\",\"msg\":\"i\"}\r\n"
            "plain text from a panic\n"
            "{\"time\":\"2025-01-01T00:00:00Z\",\"level\":\"WARN\",\"msg\":\"w\"}\n"
            "{\"time\":\"2025-01-01T00:00:00Z\",\"level\":\"ERROR\",\"msg\":\"e\"}\n"
            "\n";

    CHECK(lastLogLines(text, std::nullopt, 50).size() == 5);
    const auto warn = lastLogLines(text, LogSeverity::Warn, 50);
    REQUIRE(warn.size() == 3);
    CHECK(warn[0] == "plain text from a panic");
    CHECK(parseLogLine(warn[1])->message == "w");
    CHECK(parseLogLine(warn[2])->message == "e");
    const auto last = lastLogLines(text, LogSeverity::Warn, 1);
    REQUIRE(last.size() == 1);
    CHECK(parseLogLine(last[0])->message == "e");
    CHECK(lastLogLines(text, std::nullopt, 0).empty());
    CHECK(lastLogLines("", std::nullopt, 50).empty());
}

TEST_CASE("A followed log gives each finished line, also of the next day") {
    const testing::TempDir temp;
    const std::filesystem::path logs = temp.file(u8"ログ");
    std::filesystem::create_directory(logs);
    const std::filesystem::path first = logs / "app-2025-01-01.jsonl";
    const std::filesystem::path second = logs / "app-2025-01-02.jsonl";
    write(first, "old line\n");

    auto tail = LogTail::open(first);
    REQUIRE(tail);
    const auto poll = [&] {
        const auto lines = tail->poll(logs);
        REQUIRE(lines);
        return *lines;
    };
    CHECK(poll().empty());  // it starts at the end

    append(first, "a\r\nb");
    CHECK(poll() == Lines{"a"});
    append(first, "c\n");
    CHECK(poll() == Lines{"bc"});

    // The day changes: what the old file gained comes first, then the new file from its start.
    write(second, "new line\n");
    append(first, "late\npartial");
    CHECK(poll() == Lines{"late", "partial", "new line"});
    append(second, "next\n\n");
    CHECK(poll() == Lines{"next"});
}

TEST_CASE("A log that is not there cannot be followed") {
    const testing::TempDir temp;
    CHECK_FALSE(LogTail::open(temp.file(u8"app-2025-01-01.jsonl")));
}

}  // namespace
}  // namespace dwso
