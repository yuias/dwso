#include "model/settings.h"

#include <windows.h>

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "base/time.h"
#include "model/config.h"
#include "model/task.h"
#include "model/task_edit.h"

namespace dwso {
namespace {

namespace fs = std::filesystem;
using Headers = std::map<std::string, std::string>;

const std::string kUrl = "https://example.com/images/photo.jpg";

Config config() {
    Config result = defaultConfig("/data/dl");
    result.download.user_agent = "AppAgent/1.0";
    result.download.max_concurrent = 10;
    return result;
}

Folder folder(std::string save_path) { return Folder{.name = "f", .save_path = std::move(save_path)}; }

DownloadTask task(std::string save_path, std::string folder_id = "f") {
    DownloadTask result = newTask(kUrl, std::move(folder_id), Config{}, now());
    result.save_path = std::move(save_path);
    return result;
}

TEST_CASE("A folder is found by its key, else by its name") {
    Config settings = config();
    settings.folders["f-123"] = Folder{.name = "downloads"};
    settings.folders["b"] = Folder{.name = "twice"};
    settings.folders["a"] = Folder{.name = "twice"};
    settings.folders["downloads"] = Folder{.name = "other"};

    CHECK(resolveFolderId(settings, "f-123") == "f-123");
    CHECK(resolveFolderId(settings, "downloads") == "downloads");  // the key comes before the name
    CHECK(folderIdByName(settings, "downloads") == "f-123");
    CHECK(resolveFolderId(settings, "twice") == "a");
    CHECK(resolveFolderId(settings, "Twice") == std::nullopt);
    CHECK(resolveFolderId(settings, "missing") == std::nullopt);
    CHECK(folderIdByName(settings, "f-123") == std::nullopt);
}

TEST_CASE("Without a named folder, a task goes to the folder default, else the first by name") {
    Config settings = config();
    CHECK(defaultFolderId(settings) == "default");

    settings.folders["z"] = Folder{.name = "alpha"};
    settings.folders["a"] = Folder{.name = "beta"};
    CHECK(defaultFolderId(settings) == "z");
    // A folder without a name is sorted by its key.
    settings.folders["ab"] = Folder{};
    CHECK(defaultFolderId(settings) == "ab");
    settings.folders["y"] = Folder{.name = "default"};
    CHECK(defaultFolderId(settings) == "y");
}

TEST_CASE("The User-Agent is that of the task, else of the folder, else of the application") {
    Config settings = config();
    settings.folders["agent"] = folder("/data/f");
    settings.folders["agent"].user_agent = "FolderAgent/1.0";
    settings.folders["plain"] = folder("/data/p");

    DownloadTask with_folder = task("/data/f", "agent");
    CHECK(userAgentFor(settings, with_folder) == "FolderAgent/1.0");
    with_folder.user_agent = "TaskAgent/1.0";
    CHECK(userAgentFor(settings, with_folder) == "TaskAgent/1.0");

    for (const std::string_view id : {"plain", "missing"}) {
        INFO(id);
        CHECK(userAgentFor(settings, task("/data/p", std::string(id))) == "AppAgent/1.0");
        CHECK(referrerFor(settings, task("/data/p", std::string(id))) == Referrer{});
    }
}

TEST_CASE("The referrer policy is that of the folder, else of the application") {
    Config settings = config();
    settings.download.referrer = {.policy = ReferrerPolicy::SameAsUrl};
    settings.folders["own"] = folder("/data/f");
    settings.folders["own"].referrer = Referrer{.policy = ReferrerPolicy::UrlOrigin};
    settings.folders["inherit"] = folder("/data/g");

    CHECK(referrerFor(settings, task("/data/f", "own")).policy == ReferrerPolicy::UrlOrigin);
    CHECK(referrerFor(settings, task("/data/f", "inherit")).policy == ReferrerPolicy::SameAsUrl);
}

TEST_CASE("The limit of a folder is its own, else the one for each folder, else the one for all") {
    Config settings = config();
    settings.folders["own"] = folder("/data/a");
    settings.folders["own"].max_concurrent = 2;
    settings.folders["inherit"] = folder("/data/b");

    CHECK(folderLimit(settings, "inherit") == 10);
    settings.download.max_concurrent_per_folder = 5;
    CHECK(folderLimit(settings, "inherit") == 5);
    CHECK(folderLimit(settings, "missing") == 5);
    CHECK(folderLimit(settings, "own") == 2);
}

TEST_CASE("The directory of a task is that of its folder unless it has one of its own") {
    Config settings = config();
    settings.folders["f"] = folder("/data/f");

    for (const std::string_view path : {"/data/f", "/data/f/", "/data/dl", "\\data\\f", "/data/./f", "\\data\\dl\\"}) {
        INFO(path);
        CHECK(saveDirectory(settings, task(std::string(path))).native() == fs::path("/data/f").native());
    }
    for (const std::string_view path : {"/data/elsewhere", "/data/F", "/data", "/data/f/sub", "data/f"}) {
        INFO(path);
        CHECK(saveDirectory(settings, task(std::string(path))).native() == fs::path(path).native());
    }
    CHECK(saveDirectory(settings, task("/data/dl", "missing")) == fs::path("/data/dl"));
    CHECK(saveDirectory(settings, task("/data/f", "missing")) == fs::path("/data/f"));
}

TEST_CASE("A path with characters outside ASCII is kept") {
    Config settings = config();
    settings.folders["f"] = folder("\\保存\\🎉");
    CHECK(saveDirectory(settings, task("/保存/🎉/")).native() == fs::path(u8"\\保存\\🎉").native());
}

// The date that Windows gives for the moment, computed apart from the code under test.
std::string localDayText(const SYSTEMTIME& utc) {
    SYSTEMTIME local{};
    REQUIRE(SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local));
    return std::format("{:04}{:02}{:02}", local.wYear, local.wMonth, local.wDay);
}

TEST_CASE("A folder with date directories uses the local date of the creation") {
    Config settings = config();
    settings.folders["f"] = folder("/data/f");
    settings.folders["f"].auto_date_directory = true;

    // Around the day: in any time zone some of these moments are on another local date than in UTC.
    for (const int hour : {0, 3, 9, 12, 15, 21, 23}) {
        INFO(hour);
        DownloadTask dated = task("/data/dl");
        dated.created_at = *parseTimestamp(std::format("2024-03-05T{:02}:30:00Z", hour));
        const std::string day = localDayText({.wYear = 2024,
                                              .wMonth = 3,
                                              .wDayOfWeek = 0,
                                              .wDay = 5,
                                              .wHour = static_cast<WORD>(hour),
                                              .wMinute = 30,
                                              .wSecond = 0,
                                              .wMilliseconds = 0});
        CHECK(day.starts_with("2024030"));
        CHECK(saveDirectory(settings, dated) == fs::path("/data/f") / day);

        // A path of the task's own is not changed.
        dated.save_path = "/data/elsewhere";
        CHECK(saveDirectory(settings, dated) == fs::path("/data/elsewhere"));
    }
}

Config moveConfig() {
    Config settings = config();
    settings.folders["old"] = Folder{.name = "old",
                                     .save_path = "/data/old",
                                     .user_agent = "old/1",
                                     .default_headers = {{"Both", "old"}, {"Old", "o"}, {"Changed", "default"}}};
    settings.folders["new"] = Folder{.name = "new",
                                     .save_path = "/data/new",
                                     .user_agent = "new/1",
                                     .default_headers = {{"Both", "new"}, {"New", "n"}, {"Own", "of the folder"}}};
    settings.folders["bare"] = Folder{.name = "bare", .save_path = "/data/bare"};
    return settings;
}

TEST_CASE("A moved task takes the values of the new folder for those that it had from the old one") {
    const Config settings = moveConfig();
    DownloadTask moved = newTask(kUrl, "old", settings, now());
    moved.headers["Changed"] = "by the user";
    moved.headers["Own"] = "of the task";
    const DownloadTask before = moved;

    adoptFolder(moved, settings, "new");

    CHECK(moved.folder_id == "new");
    CHECK(moved.save_path == "/data/new");
    CHECK(moved.user_agent == "new/1");
    CHECK(moved.headers == Headers{{"Both", "new"}, {"Changed", "by the user"}, {"New", "n"}, {"Own", "of the task"}});
    CHECK(moved.filename == before.filename);
    CHECK(moved.logs == before.logs);
}

TEST_CASE("A moved task keeps a path and a User-Agent of its own") {
    const Config settings = moveConfig();
    DownloadTask moved = newTask(kUrl, "old", settings, now());
    moved.save_path = "/data/mine";
    moved.user_agent = "mine/1";

    adoptFolder(moved, settings, "new");
    CHECK(moved.save_path == "/data/mine");
    CHECK(moved.user_agent == "mine/1");
}

TEST_CASE("The default directory and another spelling of the old folder count as inherited") {
    const Config settings = moveConfig();
    for (const std::string_view path : {"/data/dl", "\\data\\old\\", "/data/./old"}) {
        INFO(path);
        DownloadTask moved = newTask(kUrl, "old", settings, now());
        moved.save_path = path;
        adoptFolder(moved, settings, "new");
        CHECK(moved.save_path == "/data/new");
    }
}

TEST_CASE("A folder without values of its own takes those of the old folder away") {
    const Config settings = moveConfig();
    DownloadTask moved = newTask(kUrl, "old", settings, now());
    adoptFolder(moved, settings, "bare");
    CHECK(moved.save_path == "/data/bare");
    CHECK_FALSE(moved.user_agent);
    CHECK(moved.headers.empty());

    // And from a folder without any, the new defaults are added.
    adoptFolder(moved, settings, "new");
    CHECK(moved.save_path == "/data/new");
    CHECK_FALSE(moved.user_agent);  // the User-Agent of the folder is found when the download runs
    CHECK(moved.headers == Headers{{"Both", "new"}, {"New", "n"}, {"Own", "of the folder"}});
}

TEST_CASE("The switches of a folder take the place of those of the application, name by name") {
    Config settings = config();
    settings.scripts.files = {{"s1.js", true}, {"s2.js", true}, {"s3.js", false}};
    settings.folders["f"] =
            Folder{.script_files = ScriptSwitches{{"s1.js", false}, {"s3.js", true}, {"own.js", false}}};

    CHECK(scriptSwitches(settings, "f") ==
          ScriptSwitches{{"s1.js", false}, {"s2.js", true}, {"s3.js", true}, {"own.js", false}});
    CHECK(scriptSwitches(settings, "unknown") == settings.scripts.files);
}

TEST_CASE("Only a folder that says so has scripts off, whatever the application says") {
    Config settings = config();
    settings.scripts.enabled = false;
    settings.folders["unset"] = Folder{};
    settings.folders["off"] = Folder{.scripts_enabled = false};

    CHECK(scriptSwitches(settings, "unset") == ScriptSwitches{});
    CHECK(scriptSwitches(settings, "off") == std::nullopt);
}

}  // namespace
}  // namespace dwso
