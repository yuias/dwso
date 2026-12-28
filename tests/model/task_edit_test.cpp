#include "model/task_edit.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "base/time.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

namespace dwso {
namespace {

const Timestamp kNow = Timestamp(std::chrono::seconds(1'700'000'000));
using Headers = std::map<std::string, std::string>;

Config config() {
    Config result = defaultConfig("downloads");
    result.folders["work"] = Folder{.name = "Work",
                                    .save_path = "folder",
                                    .user_agent = "agent/1",
                                    .default_headers = {{"Cookie", "a=b"}, {"X-Default", "1"}}};
    result.folders["plain"] = Folder{.name = "default", .save_path = "plain-folder"};
    return result;
}

DownloadTask newTask() { return dwso::newTask("https://host/f", "plain", config(), kNow); }

TEST_CASE("A new task has the defaults of its folder") {
    const Config settings = config();
    const DownloadTask task = dwso::newTask("https://host/dir/a.bin", "work", settings, kNow);

    CHECK(task.url == "https://host/dir/a.bin");
    CHECK(task.filename == "a.bin");
    CHECK(task.save_path == "folder");
    CHECK(task.folder_id == "work");
    CHECK(task.status == DownloadStatus::Pending);
    CHECK(task.created_at == kNow);
    CHECK(task.user_agent == "agent/1");
    CHECK(task.headers == Headers{{"Cookie", "a=b"}, {"X-Default", "1"}});
    CHECK(task.logs ==
          std::vector<LogEntry>{
                  {.timestamp = kNow, .level = LogLevel::Info, .message = "Download task created in folder 'Work'"}});
    CHECK(neverStarted(task));
    // Nothing else is set.
    DownloadTask expected{.id = task.id,
                          .url = task.url,
                          .filename = task.filename,
                          .save_path = task.save_path,
                          .folder_id = task.folder_id,
                          .created_at = kNow,
                          .headers = task.headers,
                          .user_agent = task.user_agent,
                          .logs = task.logs};
    CHECK(task == expected);
    CHECK(dwso::newTask(task.url, "work", settings, kNow).id != task.id);
}

TEST_CASE("A new task of a folder that the configuration lacks goes to the default directory") {
    const DownloadTask task = dwso::newTask("https://host/a:b*c", "gone", config(), kNow);
    CHECK(task.save_path == "downloads");
    CHECK(task.folder_id == "gone");
    CHECK(task.filename == "a_b_c");
    CHECK(task.headers.empty());
    CHECK_FALSE(task.user_agent);
    REQUIRE(task.logs.size() == 1);
    CHECK(task.logs.front().message == "Download task created in folder 'gone'");
}

TEST_CASE("Headers given for one task are applied on top of those of the folder, which stays unchanged") {
    const Config settings = config();
    DownloadTask task = dwso::newTask("https://example.com/f.zip", "work", settings, kNow);
    setHeader(task, "X-Extra", "2");
    setHeader(task, "Referer", "https://example.org/");
    setHeader(task, "x-default", "own");

    CHECK(task.headers ==
          Headers{{"Cookie", "a=b"}, {"X-Extra", "2"}, {"Referer", "https://example.org/"}, {"x-default", "own"}});
    CHECK(settings.folders.at("work").default_headers == Headers{{"Cookie", "a=b"}, {"X-Default", "1"}});
}

TEST_CASE("Setting a header replaces one of the same name without regard to case") {
    DownloadTask task = newTask();
    task.headers = {{"referer", "https://old/"}};
    setHeader(task, "Referer", "https://new/");
    CHECK(task.headers == Headers{{"Referer", "https://new/"}});
}

TEST_CASE("Removing a header ignores case and tells whether there was one") {
    DownloadTask task = newTask();
    task.headers = {{"X-Test", "1"}};
    CHECK(removeHeader(task, "x-test"));
    CHECK(task.headers.empty());
    CHECK_FALSE(removeHeader(task, "x-test"));
}

TEST_CASE("Every spelling of a header is replaced or removed") {
    DownloadTask task;
    task.headers = {{"Referer", "a"}, {"referer", "b"}, {"X-Test", "c"}};
    setHeader(task, "REFERER", "d");
    CHECK(task.headers == std::map<std::string, std::string>{{"REFERER", "d"}, {"X-Test", "c"}});

    task.headers = {{"Referer", "a"}, {"referer", "b"}};
    CHECK(removeHeader(task, "Referer"));
    CHECK(task.headers.empty());
}

TEST_CASE("The headers of a task are replaced: added, changed and removed, and the others stay") {
    DownloadTask task{.headers = {{"Cookie", "a=1"}, {"X-Old", "1"}, {"X-Same", "s"}}};

    replaceHeaders(task, {{"Cookie", "a=2"}, {"X-New", "n"}, {"X-Same", "s"}});

    CHECK(task.headers == std::map<std::string, std::string>{{"Cookie", "a=2"}, {"X-New", "n"}, {"X-Same", "s"}});
}

TEST_CASE("A header that is replaced in another spelling leaves the new value only") {
    // A script adds `referer` to an object that has `Referer`, or the reverse, which sorts before the old name.
    DownloadTask task{.headers = {{"Referer", "old"}}};
    replaceHeaders(task, {{"Referer", "old"}, {"referer", "new"}});
    CHECK(task.headers == std::map<std::string, std::string>{{"referer", "new"}});

    task.headers = {{"referer", "old"}};
    replaceHeaders(task, {{"Referer", "new"}, {"referer", "old"}});
    CHECK(task.headers == std::map<std::string, std::string>{{"Referer", "new"}});
}

TEST_CASE("In an edit of headers the referrer wins over a header, and a removal over both") {
    DownloadTask task = newTask();
    task.headers = {{"Referer", "https://old/"}, {"Kept", "k"}, {"Gone", "g"}};

    applyHeaderEdit(task, {.referrer = "https://new/",
                           .set_headers = {{"referer", "https://header/"}, {"A", "1"}},
                           .remove_headers = {"gone"}});
    CHECK(task.headers == Headers{{"A", "1"}, {"Kept", "k"}, {"Referer", "https://new/"}});

    applyHeaderEdit(task, {.clear_referrer = true});
    CHECK(task.headers == Headers{{"A", "1"}, {"Kept", "k"}});

    applyHeaderEdit(task, {.set_headers = {{"A", "2"}}, .remove_headers = {"a"}});
    CHECK(task.headers == Headers{{"Kept", "k"}});

    // A referrer that is set after clearing is kept.
    applyHeaderEdit(task, {.referrer = "https://again/", .clear_referrer = true});
    CHECK(task.headers == Headers{{"Kept", "k"}, {"Referer", "https://again/"}});
}

TEST_CASE("A name can be chosen while the task is pending, has no byte and no name taken") {
    DownloadTask task = newTask();
    CHECK(neverStarted(task));

    task.downloaded = 1;
    CHECK_FALSE(neverStarted(task));
    task.downloaded = 0;

    task.filename_settled = true;
    CHECK_FALSE(neverStarted(task));
    task.filename_settled = false;

    task.status = DownloadStatus::Paused;
    CHECK_FALSE(neverStarted(task));
}

TEST_CASE("A chosen name is sanitised, and both names of the task are set") {
    DownloadTask task = newTask();
    setUserFilename(task, "my<file>.bin");
    CHECK(task.filename == "my_file_.bin");
    CHECK(task.user_filename == "my_file_.bin");

    setUserFilename(task, "..\\..\\x");
    CHECK(task.filename == ".._.._x");
    CHECK(task.user_filename == ".._.._x");
}

TEST_CASE("Log entries are appended in order with their levels") {
    DownloadTask task = newTask();
    task.logs.clear();
    addLog(task, LogLevel::Info, "i", kNow);
    addLog(task, LogLevel::Warn, "w", kNow + std::chrono::seconds(1));
    addLog(task, LogLevel::Error, "e", kNow);
    CHECK(task.logs ==
          std::vector<LogEntry>{{.timestamp = kNow, .level = LogLevel::Info, .message = "i"},
                                {.timestamp = kNow + std::chrono::seconds(1), .level = LogLevel::Warn, .message = "w"},
                                {.timestamp = kNow, .level = LogLevel::Error, .message = "e"}});
}

TEST_CASE("Forgetting a part removes what describes it, and nothing else") {
    DownloadTask task = newTask();
    task.filename_settled = true;
    task.filename = "kept.bin";
    task.user_filename = "kept.bin";
    task.downloaded = 10;
    task.size = 20;
    task.etag = "\"e\"";
    task.last_modified = "Wed, 21 Oct 2015 07:28:00 GMT";
    task.resume_supported = true;
    task.retry_count = 3;
    task.error_message = "boom";
    task.last_status_code = 503;
    task.status = DownloadStatus::Error;

    DownloadTask expected = task;
    expected.filename_settled = false;
    expected.downloaded = 0;
    expected.size.reset();
    expected.etag.reset();
    expected.last_modified.reset();

    forgetPart(task);
    CHECK(task == expected);
}

}  // namespace
}  // namespace dwso
