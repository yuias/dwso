#include "front/task_facts.h"

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <utility>
#include <vector>

namespace dwso {
namespace {

TEST_CASE("The error of a status of an error starts with the title of the status") {
    const DownloadTask task{.error_message = "Server said no", .last_status_code = 404};
    const std::optional<TaskError> error = errorOf(task);
    REQUIRE(error.has_value());
    CHECK(error->text.substr(0, error->title) == "HTTP 404 - Not Found");
    CHECK(error->text.size() > error->title);
}

TEST_CASE("An error without a status of an error is its message alone") {
    const DownloadTask task{.error_message = "Connection was reset", .last_status_code = 200};
    const std::optional<TaskError> error = errorOf(task);
    REQUIRE(error.has_value());
    CHECK(error->text == "Connection was reset");
    CHECK(error->title == 0);
}

TEST_CASE("The referrer is apart, and the other headers are in the order of their names with secrets masked") {
    DownloadTask task;
    task.headers = {{"X-Trace", "1"}, {"referer", "https://example.com/"}, {"cookie", "sid=abc"}};
    const ShownHeaders headers = headersOf(task);
    CHECK(headers.referrer == "https://example.com/");
    CHECK(headers.others ==
          std::vector<std::pair<std::string, std::string>>{{"cookie", "<redacted>"}, {"X-Trace", "1"}});
}

TEST_CASE("A download that waits for a slot is not among those that run") {
    Snapshot snapshot;
    snapshot.folders = {{.id = "a",
                         .rows = {{.status = DownloadStatus::Downloading, .speed = 100.0},
                                  {.status = DownloadStatus::Downloading, .waiting = true}}},
                        {.id = "b", .rows = {{.status = DownloadStatus::Downloading, .speed = 50.0}}}};
    const Running now = running(snapshot);
    CHECK(now.count == 2);
    CHECK(now.speed == 150.0);
}

}  // namespace
}  // namespace dwso
