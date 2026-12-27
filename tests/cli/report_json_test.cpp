#include "cli/report_json.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/uuid.h"
#include "cli/report.h"
#include "model/completion_log.h"
#include "model/config.h"
#include "model/messages.h"
#include "model/task.h"

// The exact text of each form of --json.

namespace dwso {
namespace {

const std::string kId = "0b7e5c52-4a0e-4f7a-9d2b-3c1f9a6e8d10";

DownloadTask task() {
    return {.id = Uuid::parse(kId).value(),
            .url = "https://example.com/a.bin",
            .filename = "a.bin",
            .save_path = "downloads",
            .folder_id = "folder-1",
            .created_at = parseTimestamp("2026-12-27T01:02:03Z").value()};
}

// The object of task() inside a text that is indented by `indent`, without the unset members.
std::string taskObject(const std::string& indent) {
    const std::vector<std::string> lines = {"{",
                                            R"(  "id": ")" + kId + R"(",)",
                                            R"(  "url": "https://example.com/a.bin",)",
                                            R"(  "filename": "a.bin",)",
                                            R"(  "save_path": "downloads",)",
                                            R"(  "folder_id": "folder-1",)",
                                            R"(  "downloaded": 0,)",
                                            R"(  "status": "pending",)",
                                            R"(  "priority": 0,)",
                                            R"(  "created_at": "2026-12-27T01:02:03Z",)",
                                            R"(  "headers": {},)",
                                            R"(  "resume_supported": false,)",
                                            R"(  "logs": [],)",
                                            R"(  "retry_count": 0,)",
                                            R"(  "filename_settled": false)",
                                            "}"};
    std::string text = lines.front();
    for (size_t i = 1; i < lines.size(); ++i) text += "\n" + indent + lines[i];
    return text;
}

TEST_CASE("A list is an array of tasks without their unset members") {
    CHECK(listJson({}) == "[]\n");
    CHECK(listJson(std::vector{task()}) == "[\n  " + taskObject("  ") + "\n]\n");
}

TEST_CASE("A task is an object without its unset members") { CHECK(taskJson(task(), false) == taskObject("") + "\n"); }

TEST_CASE("The reply to add has null for a start that did not fail") {
    CHECK(addedJson({.added = {{.id = Uuid::parse(kId).value(), .url = "u", .folder_id = "f"}},
                     .skipped = {{.url = "v", .reason = "duplicate"}}}) ==
          "{\n  \"added\": [\n    {\n      \"id\": \"" + kId +
                  "\",\n      \"url\": \"u\",\n      \"folder_id\": \"f\",\n      \"started\": false,\n"
                  "      \"start_error\": null\n    }\n  ],\n  \"skipped\": [\n    {\n      \"url\": \"v\",\n"
                  "      \"reason\": \"duplicate\"\n    }\n  ]\n}\n");
    CHECK(addedJson({}) == "{\n  \"added\": [],\n  \"skipped\": []\n}\n");
}

TEST_CASE("The result of wait has null for a task that is gone, and else a task without its unset members") {
    CHECK(waitedJson({.outcome = WaitOutcome::Removed}) == "{\n  \"outcome\": \"removed\",\n  \"task\": null\n}\n");
    CHECK(waitedJson({.outcome = WaitOutcome::Timeout}) == "{\n  \"outcome\": \"timeout\",\n  \"task\": null\n}\n");
    CHECK(waitedJson({.outcome = WaitOutcome::Paused, .task = task()}) ==
          "{\n  \"outcome\": \"paused\",\n  \"task\": " + taskObject("  ") + "\n}\n");
}

TEST_CASE("The status of the daemon has its keys in the order of the reply") {
    CHECK(daemonStatusJson({.pid = 42,
                            .version = "0.1.0",
                            .uptime_secs = 60,
                            .pipe_name = "p",
                            .config_dir = "c",
                            .pending = 1,
                            .history = 2}) ==
          "{\n  \"pid\": 42,\n  \"version\": \"0.1.0\",\n  \"protocol\": 1,\n  \"uptime_secs\": 60,\n"
          "  \"pipe_name\": \"p\",\n  \"config_dir\": \"c\",\n  \"scripts_active\": false,\n  \"pending\": 1,\n"
          "  \"downloading\": 0,\n  \"paused\": 0,\n  \"error\": 0,\n  \"history\": 2\n}\n");
}

TEST_CASE("The configuration has the keys of config.toml without the unset ones and the hidden one") {
    Config config = defaultConfig("downloads");
    config.download.user_agent = "agent";
    config.scripts.heap_limit_factor = 3.0;
    config.folders["f"] = {
            .name = "default", .save_path = "downloads", .referrer = Referrer{.policy = ReferrerPolicy::UrlOrigin}};
    CHECK(configJson(config) == R"({
  "general": {
    "language": "en",
    "theme": "classic",
    "skip_download_preview": true
  },
  "download": {
    "default_directory": "downloads",
    "max_concurrent": 3,
    "retry_count": 3,
    "retry_delay_secs": 5,
    "user_agent": "agent",
    "referrer": {
      "policy": "none"
    },
    "claim_wait_ms": 2000
  },
  "network": {
    "connect_timeout_secs": 30,
    "request_timeout_secs": 300
  },
  "scripts": {
    "enabled": true,
    "directory": "scripts",
    "timeout_secs": 30,
    "files": {}
  },
  "gui": {
    "theme": "system",
    "density": "comfortable",
    "drawing": "software",
    "on_close": "exit",
    "font_family": "",
    "font_size": 13,
    "log_font_family": "",
    "log_font_size": 12
  },
  "keybindings": {},
  "folders": {
    "f": {
      "name": "default",
      "save_path": "downloads",
      "auto_date_directory": false,
      "auto_start_downloads": false,
      "prevent_duplicate_url": false,
      "referrer": {
        "policy": "url_origin"
      }
    }
  }
}
)");
}

TEST_CASE("The list of folders has null for what a folder inherits") {
    Config config = defaultConfig("downloads");
    CHECK(folderListJson(config) == "[]\n");
    config.folders["f"] = {.name = "default", .save_path = "downloads"};
    CHECK(folderListJson(config) ==
          "[\n  {\n    \"id\": \"f\",\n    \"name\": \"default\",\n    \"save_path\": \"downloads\",\n"
          "    \"auto_date_directory\": false,\n    \"auto_start_downloads\": false,\n    \"scripts_enabled\": null,\n"
          "    \"max_concurrent\": null\n  }\n]\n");
}

TEST_CASE("A folder has null for what it inherits and an object for its headers") {
    CHECK(folderJson("f", {.name = "default", .save_path = "downloads"}) ==
          "{\n  \"id\": \"f\",\n  \"name\": \"default\",\n  \"save_path\": \"downloads\",\n"
          "  \"auto_date_directory\": false,\n  \"auto_start_downloads\": false,\n  \"scripts_enabled\": null,\n"
          "  \"max_concurrent\": null,\n  \"user_agent\": null,\n  \"default_headers\": {},\n"
          "  \"script_files\": null\n}\n");
}

TEST_CASE("The history has every key of an entry and writes a whole duration with .0") {
    CHECK(historyJson({}) == "[]\n");
    const std::vector<CompletedEntry> entries = {{.id = Uuid::parse(kId).value(),
                                                  .url = "u",
                                                  .filename = "a.bin",
                                                  .folder_id = "f",
                                                  .duration_secs = 10.0,
                                                  .status = "completed"}};
    CHECK(historyJson(entries) ==
          "[\n  {\n    \"id\": \"" + kId +
                  "\",\n    \"url\": \"u\",\n    \"filename\": \"a.bin\",\n    \"folder_id\": \"f\",\n"
                  "    \"size\": null,\n    \"started_at\": null,\n    \"completed_at\": null,\n"
                  "    \"duration_secs\": 10.0,\n    \"status\": \"completed\",\n    \"error_message\": null\n  }\n]\n");
}

TEST_CASE("The statistics write a whole average with .0") {
    CHECK(statisticsJson({.total = 2, .pending = 1, .paused = 1, .history_completed = 2, .history_errors = 1}) ==
          "{\n  \"queue\": {\n    \"total\": 2,\n    \"pending\": 1,\n    \"downloading\": 0,\n    \"paused\": 1,\n"
          "    \"completed\": 0,\n    \"error\": 0\n  },\n  \"bytes\": {\n    \"total\": 0,\n    \"downloaded\": 0\n"
          "  },\n  \"history\": {\n    \"completed\": 2,\n    \"errors\": 1,\n    \"avg_duration_secs\": 0.0\n  }\n}\n");
}

TEST_CASE("The state of the manager lists the ids of the tasks") {
    CHECK(managerStateJson({}, 0) == "{\n  \"total_tasks\": 0,\n  \"active_downloads\": 0,\n  \"task_ids\": []\n}\n");
    CHECK(managerStateJson(std::vector{task()}, 1) ==
          "{\n  \"total_tasks\": 1,\n  \"active_downloads\": 1,\n  \"task_ids\": [\n    \"" + kId + "\"\n  ]\n}\n");
}

TEST_CASE("The folder slots are an object by the key of the folder") {
    CHECK(folderSlotsJson({}) == "{}\n");
    CHECK(folderSlotsJson(std::vector{task()}) ==
          "{\n  \"folder-1\": {\n    \"total\": 1,\n    \"active\": 0,\n    \"task_ids\": [\n      \"" + kId +
                  "\"\n    ]\n  }\n}\n");
}

TEST_CASE("The check of the queue says whether it is valid") {
    CHECK(queueCheckJson(1, {}) == "{\n  \"total_tasks\": 1,\n  \"issues\": [],\n  \"is_valid\": true\n}\n");
    const std::vector<std::string> issues = {"one"};
    CHECK(queueCheckJson(1, issues) ==
          "{\n  \"total_tasks\": 1,\n  \"issues\": [\n    \"one\"\n  ],\n  \"is_valid\": false\n}\n");
}

}  // namespace
}  // namespace dwso
