#include "model/queue_file.h"

#include <share.h>
#include <stdio.h>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "base/file.h"
#include "base/time.h"
#include "base/uuid.h"
#include "model/task.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

constexpr std::string_view kId = "3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10";

// A queue with one task that has only the members which may not be missing.
constexpr std::string_view kMinimal = R"({
  "version": 1,
  "tasks": [
    {
      "id": "3f2b8a52-8f6c-4d41-9b7e-5c1d2a6e9f10",
      "url": "https://example.com/a.bin",
      "filename": "a.bin",
      "save_path": "downloads",
      "folder_id": "f",
      "downloaded": 0,
      "status": "pending",
      "priority": 0,
      "created_at": "2026-01-02T03:04:05Z",
      "headers": {},
      "resume_supported": false,
      "logs": [],
      "retry_count": 0,
      "filename_settled": false
    }
  ]
})";

Timestamp timeOf(std::string_view text) {
    const auto time = parseTimestamp(text);
    REQUIRE(time);
    return *time;
}

DownloadTask minimalTask() {
    return {.id = *Uuid::parse(kId),
            .url = "https://example.com/a.bin",
            .filename = "a.bin",
            .save_path = "downloads",
            .folder_id = "f",
            .created_at = timeOf("2026-01-02T03:04:05Z")};
}

DownloadTask fullTask() {
    DownloadTask task = minimalTask();
    task.url = "https://example.com/日本.zip";
    task.filename = "日本.zip";
    task.save_path = R"(\\server\share\保存)";
    task.size = UINT64_MAX;
    task.downloaded = 1234;
    task.status = DownloadStatus::Deleted;
    task.priority = INT32_MIN;
    task.started_at = timeOf("2026-01-02T03:04:05.123Z");
    task.completed_at = timeOf("2026-01-02T03:04:05.123456Z");
    task.headers = {{"Cookie", "a=b"}, {"Referer", "https://example.com/"}};
    task.user_agent = "Agent/1.0";
    task.resume_supported = true;
    task.etag = "\"abc\"";
    task.last_modified = "Fri, 02 Jan 2026 03:04:05 GMT";
    task.error_message = "failed:\nno route";
    task.logs = {{.timestamp = timeOf("2026-01-02T03:04:05.123456789Z"), .level = LogLevel::Info, .message = "a"},
                 {.timestamp = timeOf("2026-01-02T03:04:06Z"), .level = LogLevel::Warn, .message = "b"},
                 {.timestamp = timeOf("2026-01-02T03:04:07Z"), .level = LogLevel::Error, .message = "c"}};
    task.retry_count = UINT32_MAX;
    task.last_status_code = UINT16_MAX;
    task.filename_settled = true;
    task.user_filename = "chosen.zip";
    return task;
}

// `kMinimal` with the first occurrence of `from` replaced.
std::string changed(std::string_view from, std::string_view to) {
    std::string text(kMinimal);
    const size_t pos = text.find(from);
    REQUIRE(pos != std::string::npos);
    text.replace(pos, from.size(), to);
    return text;
}

// `kMinimal` with more members at the end of the task.
std::string withMembers(std::string_view members) {
    return changed(R"("filename_settled": false)", std::string(R"("filename_settled": false,)") + std::string(members));
}

std::string errorOf(std::string_view text) {
    const auto tasks = decodeQueue(text, "queue.json");
    REQUIRE_FALSE(tasks);
    return tasks.error().message;
}

TEST_CASE("A minimal queue is written with its keys and an indentation of 2") {
    CHECK(encodeQueue(std::vector{minimalTask()}) == kMinimal);
    CHECK(encodeQueue({}) == "{\n  \"version\": 1,\n  \"tasks\": []\n}");
}

TEST_CASE("Every member of a task is written in the order of the table and read back") {
    const std::vector tasks{fullTask(), minimalTask()};
    const std::string text = encodeQueue(tasks);
    const auto read = decodeQueue(text, "queue.json");
    REQUIRE(read);
    CHECK(*read == tasks);

    size_t previous = 0;
    for (const std::string_view key : {"id",
                                       "url",
                                       "filename",
                                       "save_path",
                                       "folder_id",
                                       "size",
                                       "downloaded",
                                       "status",
                                       "priority",
                                       "created_at",
                                       "started_at",
                                       "completed_at",
                                       "headers",
                                       "user_agent",
                                       "resume_supported",
                                       "etag",
                                       "last_modified",
                                       "error_message",
                                       "logs",
                                       "retry_count",
                                       "last_status_code",
                                       "filename_settled",
                                       "user_filename"}) {
        const size_t pos = text.find("\"" + std::string(key) + "\":");
        INFO(key);
        REQUIRE(pos != std::string::npos);
        CHECK(pos > previous);
        previous = pos;
    }
    CHECK(text.contains(R"("logs": [
        {
          "timestamp": "2026-01-02T03:04:05.123456789Z",
          "level": "info",
          "message": "a"
        },)"));
    CHECK(text.contains(R"("headers": {
        "Cookie": "a=b",)"));
}

TEST_CASE("A time is written with 0, 3, 6 or 9 digits of the second") {
    for (const std::string_view time : {"2026-01-02T03:04:05Z", "2026-01-02T03:04:05.100Z",
                                        "2026-01-02T03:04:05.000100Z", "2026-01-02T03:04:05.000000100Z"}) {
        const std::string text = changed("2026-01-02T03:04:05Z", time);
        const auto tasks = decodeQueue(text, "queue.json");
        REQUIRE(tasks);
        CHECK(encodeQueue(*tasks) == text);
    }
}

TEST_CASE("Every status is read and written with its name") {
    for (const std::string_view status : {"pending", "downloading", "paused", "completed", "error", "deleted"}) {
        const std::string text = changed("pending", status);
        const auto tasks = decodeQueue(text, "queue.json");
        REQUIRE(tasks);
        CHECK(encodeQueue(*tasks) == text);
    }
}

TEST_CASE("The members which may be missing get no value or an empty one") {
    std::string text = changed("\"headers\": {},", "");
    text.erase(text.find("\"logs\": [],"), std::string_view("\"logs\": [],").size());
    const auto tasks = decodeQueue(text, "queue.json");
    REQUIRE(tasks);
    CHECK(*tasks == std::vector{minimalTask()});
}

TEST_CASE("An unknown key is ignored and not written again") {
    const std::string text = withMembers(R"("added": {"list": [1, null, "x"]}, "ids": 1, "Url": 2)");
    const auto tasks = decodeQueue(text, "queue.json");
    REQUIRE(tasks);
    CHECK(encodeQueue(*tasks) == kMinimal);
    CHECK(decodeQueue(changed("\"version\": 1,", "\"version\": 1, \"other\": [],"), "queue.json"));
}

TEST_CASE("The value of an unknown key must be valid JSON") {
    for (const std::string_view value : {"[1,}", "tru", "01", R"("\q")", "[1 2]", "{\"a\" 1}", "\"a\tb\""}) {
        INFO(value);
        CHECK(errorOf(withMembers("\"added\": " + std::string(value))).starts_with("parse queue.json: "));
    }
}

TEST_CASE("An unknown key must be a valid JSON string") {
    for (const std::string_view key : {R"("a\qb")", "\"a\tb\"",
                                       "\"a\x01"
                                       "b\""}) {
        INFO(key);
        CHECK(errorOf(withMembers(std::string(key) + ": 1")).starts_with("parse queue.json: "));
    }
}

TEST_CASE("null is an unset optional member") {
    const std::string text = withMembers(
            R"("size": null, "started_at": null, "completed_at": null, "user_agent": null, "etag": null,)"
            R"( "last_modified": null, "error_message": null, "last_status_code": null, "user_filename": null)");
    const auto tasks = decodeQueue(text, "queue.json");
    REQUIRE(tasks);
    CHECK(*tasks == std::vector{minimalTask()});
}

TEST_CASE("null for another member is an error") {
    for (const std::string_view key :
         {"id", "url", "filename", "save_path", "folder_id", "downloaded", "status", "priority", "created_at",
          "headers", "resume_supported", "logs", "retry_count", "filename_settled"}) {
        INFO(key);
        std::string text(kMinimal);
        const size_t start = text.find("\"" + std::string(key) + "\": ") + key.size() + 4;
        size_t end = text.find('\n', start);
        if (text[end - 1] == ',') --end;
        text.replace(start, end - start, "null");
        CHECK(errorOf(text).starts_with("parse queue.json: "));
    }
    CHECK(errorOf(withMembers(R"("headers": {"a": null})")).starts_with("parse queue.json: "));
}

TEST_CASE("A member which may not be missing is required") {
    for (const std::string_view key : {"id", "url", "filename", "save_path", "folder_id", "downloaded", "status",
                                       "priority", "created_at", "resume_supported", "retry_count"}) {
        INFO(key);
        std::string text(kMinimal);
        const size_t start = text.find("\"" + std::string(key) + "\": ");
        text.erase(start, text.find('\n', start) - start);
        CHECK(errorOf(text).starts_with("parse queue.json: missing_key " + std::string(key)));
    }
    std::string text = changed(",\n      \"filename_settled\": false", "");
    CHECK(errorOf(text).starts_with("parse queue.json: missing_key filename_settled"));
    CHECK(errorOf(R"({"tasks": []})").starts_with("parse queue.json: missing_key version"));
    CHECK(errorOf(R"({"version": 1})").starts_with("parse queue.json: missing_key tasks"));
    CHECK(errorOf(withMembers(R"("logs": [{"level": "info", "message": "m"}])"))
                  .starts_with("parse queue.json: missing_key timestamp"));
}

TEST_CASE("A value that does not fit fails the whole text") {
    const struct {
        std::string_view from;
        std::string_view to;
    } cases[] = {
            {"\"pending\"", "\"waiting\""},
            {"\"pending\"", "\"Pending\""},
            {"\"pending\"", "0"},
            {"\"downloaded\": 0", "\"downloaded\": -1"},
            {"\"downloaded\": 0", "\"downloaded\": 1.5"},
            {"\"downloaded\": 0", "\"downloaded\": \"0\""},
            {"\"downloaded\": 0", "\"downloaded\": 18446744073709551616"},
            {"\"priority\": 0", "\"priority\": 2147483648"},
            {"\"retry_count\": 0", "\"retry_count\": 4294967296"},
            {"\"retry_count\": 0", "\"retry_count\": 0, \"last_status_code\": 65536"},
            {"\"resume_supported\": false", "\"resume_supported\": 0"},
            {"\"url\": \"https://example.com/a.bin\"", "\"url\": 1"},
            {kId, "3f2b8a52"},
            {"2026-01-02T03:04:05Z", "2026-01-02"},
            {"\"headers\": {}", "\"headers\": []"},
            {"\"logs\": []", "\"logs\": {}"},
            {"\"logs\": []", R"("logs": [{"timestamp": "2026-01-02T03:04:05Z", "level": "debug", "message": "m"}])"},
    };
    for (const auto& [from, to] : cases) {
        INFO(to);
        CHECK(errorOf(changed(from, to)).starts_with("parse queue.json: "));
    }
}

TEST_CASE("An error names the line and the column") {
    CHECK(errorOf(changed("\"pending\"", "\"waiting\"")) == "parse queue.json: unexpected_enum at line 11 column 18");
    CHECK(errorOf(changed(kId, "x")) == "parse queue.json: syntax_error invalid UUID at line 5 column 16");
    // Columns count characters, not bytes.
    CHECK(errorOf(R"({"日本": 1 x})").ends_with("at line 1 column 10"));
}

TEST_CASE("Only white space may follow the value") {
    CHECK(decodeQueue(std::string(kMinimal) + " \r\n\t\n", "queue.json"));
    for (const std::string_view rest : {"x", "{}", ",", "\n]"}) {
        INFO(rest);
        CHECK(errorOf(std::string(kMinimal) + std::string(rest)).starts_with("parse queue.json: "));
    }
}

TEST_CASE("Text that is not the JSON of a queue is an error") {
    for (const std::string_view text : {std::string_view(""), std::string_view("null"), std::string_view("[1, []]"),
                                        std::string_view("{\"version\":1,\"tasks\":["), std::string_view("{,}"),
                                        std::string_view("\xEF\xBB\xBF{\"version\":1,\"tasks\":[]}")}) {
        INFO(text);
        CHECK(errorOf(text).starts_with("parse queue.json: "));
    }
}

TEST_CASE("A text that is not UTF-8 is an error, also in a value that is not used") {
    CHECK(errorOf(changed("a.bin\",\n", "\xFF\",\n")) == "parse queue.json: the text is not UTF-8");
    CHECK(errorOf(withMembers("\"added\": \"\xC0\xAF\"")) == "parse queue.json: the text is not UTF-8");
}

TEST_CASE("Only version 1 is read") {
    const auto tasks = decodeQueue(R"({"tasks":[],"version":1})", "queue.json");
    REQUIRE(tasks);
    CHECK(tasks->empty());
    CHECK(errorOf(R"({"version":2,"tasks":[]})") == "queue.json has version 2; this build supports version 1");
    CHECK(errorOf(R"({"version":0,"tasks":[]})") == "queue.json has version 0; this build supports version 1");
}

TEST_CASE("Control characters in texts survive writing and reading") {
    DownloadTask task = minimalTask();
    std::string value;
    for (char c = 0; c < 0x20; ++c) value += c;
    value += "\x7F\"\\/";
    task.headers = {{value, value}};
    task.filename = value;
    const std::string text = encodeQueue(std::vector{task});
    CHECK(text.contains(R"(\u0000\u0001\u0002\u0003\u0004\u0005\u0006\u0007\b\t\n\u000B\f\r\u000E\u000F\u0010)"));
    CHECK(text.contains("\\u001F\x7F\\\"\\\\/"));
    const auto read = decodeQueue(text, "queue.json");
    REQUIRE(read);
    CHECK(*read == std::vector{task});
}

auto entryCount(const std::filesystem::path& directory) {
    return std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator());
}

std::string refusal(const std::filesystem::path& path) {
    return pathText(path) + " failed to load; refusing to overwrite it, fix or remove it first";
}

TEST_CASE("A missing queue gives no tasks, and saving creates the directory") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"設定") / "queue.json";
    QueueFile file(path);
    const auto none = file.load();
    REQUIRE(none);
    CHECK(none->empty());
    REQUIRE(file.save(std::vector{fullTask()}));
    CHECK(testing::readFile(path) == encodeQueue(std::vector{fullTask()}));
    const auto tasks = file.load();
    REQUIRE(tasks);
    CHECK(*tasks == std::vector{fullTask()});
}

TEST_CASE("A queue that did not load is not overwritten") {
    for (const std::string_view content :
         {std::string_view("not json"), std::string_view(""), std::string_view(R"({"version":2,"tasks":[]})"),
          std::string_view(R"({"tasks":[]})"), std::string_view("\xFF")}) {
        INFO(content);
        const testing::TempDir temp;
        const std::filesystem::path path = temp.file(u8"queue.json");
        REQUIRE(writeAtomic(path, content));
        QueueFile file(path);
        const auto tasks = file.load();
        REQUIRE_FALSE(tasks);
        CHECK(tasks.error().message.contains(pathText(path)));

        for (int i = 0; i < 2; ++i) {
            const auto saved = file.save(std::vector{minimalTask()});
            REQUIRE_FALSE(saved);
            CHECK(saved.error().message == refusal(path));
        }
        CHECK(testing::readFile(path) == content);
        CHECK(entryCount(temp.path()) == 1);

        REQUIRE(writeAtomic(path, kMinimal));
        CHECK_FALSE(file.save({}));  // not before a load has succeeded
        REQUIRE(file.load());
        REQUIRE(file.save({}));
        CHECK(testing::readFile(path) == encodeQueue({}));
    }
}

TEST_CASE("A queue that has not been loaded is not overwritten") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"queue.json");
    REQUIRE(writeAtomic(path, kMinimal));
    QueueFile file(path);
    CHECK_FALSE(file.save({}));
    CHECK(testing::readFile(path) == kMinimal);
}

TEST_CASE("A queue that cannot be read is not overwritten") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"queue.json");
    REQUIRE(writeAtomic(path, kMinimal));
    QueueFile file(path);

    FILE* holder = _wfsopen(path.c_str(), L"rb", _SH_DENYRW);
    REQUIRE(holder != nullptr);
    const auto tasks = file.load();
    fclose(holder);

    REQUIRE_FALSE(tasks);
    CHECK(tasks.error().message.starts_with("read " + pathText(path) + ": "));
    const auto saved = file.save({});
    REQUIRE_FALSE(saved);
    CHECK(saved.error().message == refusal(path));
    CHECK(testing::readFile(path) == kMinimal);

    // A file that has been removed loads as no tasks, which ends the refusal.
    std::filesystem::remove(path);
    REQUIRE(file.load());
    CHECK(file.save({}));
}

TEST_CASE("A directory in the place of the queue is an error of load and of save") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"queue.json");
    std::filesystem::create_directory(path);
    QueueFile file(path);
    CHECK_FALSE(file.load());
    CHECK_FALSE(file.save({}));
    CHECK(std::filesystem::is_directory(path));
}

TEST_CASE("A task with a text that is not UTF-8 is not saved") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"queue.json");
    QueueFile file(path);
    REQUIRE(file.load());
    REQUIRE(file.save(std::vector{minimalTask()}));
    DownloadTask task = minimalTask();
    task.url = "\xFF";
    const auto saved = file.save(std::vector{task});
    REQUIRE_FALSE(saved);
    CHECK(saved.error().message.ends_with("a text of a task is not UTF-8"));
    CHECK(testing::readFile(path) == kMinimal);
}

TEST_CASE("A directory that cannot be created is an error of save") {
    const testing::TempDir temp;
    REQUIRE(writeAtomic(temp.file(u8"file"), ""));
    QueueFile file(temp.file(u8"file") / "queue.json");
    REQUIRE(file.load());
    const auto saved = file.save({});
    REQUIRE_FALSE(saved);
    CHECK(saved.error().message.starts_with("create config directory: "));
}

}  // namespace
}  // namespace dwso
