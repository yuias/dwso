// The commands on downloads without a daemon, on a real engine whose attempts the test chooses.

#include "cli/task_commands.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "base/uuid.h"
#include "cli/arguments.h"
#include "cli/engine_fixture.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/task.h"

namespace dwso {
namespace {

using testing::queuedTask;
using testing::ScriptedAttempts;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

struct Home : testing::CliHome {
    int run(const Command& command) {
        output.clear();
        errors.clear();
        const auto options = [this] {
            EngineOptions made = engine();
            made.second = 1ms;
            made.on_queue_write = on_queue_write;
            return made;
        };
        return runOwnCommand(command, {.engine = options, .log = log, .io = streams(), .pause = [] {}});
    }

    std::function<void(std::span<const DownloadTask>)> on_queue_write;
};

std::string idOf(const DownloadTask& task) { return task.id.text(); }

TEST_CASE("add without a daemon queues and saves, and starts nothing") {
    Home home;
    home.config.folders["a"].auto_start_downloads = true;
    home.write();

    CHECK(home.run(command::Add{.url = "http://host.test/f[1-3].bin", .quiet = true}) == 0);
    CHECK(home.errors.empty());
    const std::vector<DownloadTask> queue = home.queue();
    REQUIRE(queue.size() == 3);
    for (const DownloadTask& task : queue) CHECK(task.status == DownloadStatus::Pending);
    CHECK(home.output == idOf(queue[0]) + "\n" + idOf(queue[1]) + "\n" + idOf(queue[2]) + "\n");
}

TEST_CASE("batch-add queues the lines of a file without blank lines and comments") {
    Home home;
    home.write();
    const fs::path file = home.temp.file(u8"urls-一覧.txt");
    std::ofstream(file) << "# a comment\n\nhttp://host.test/a[1-2]\r\n  http://host.test/b  \nnot a url\n";

    CHECK(home.run(command::BatchAdd{.file = pathText(file), .folder = "other"}) == 0);
    CHECK(home.output == "Added 3 download(s) from " + pathText(file) + "\n");
    CHECK(home.errors == "Skipping invalid URL: not a url\n");
    const std::vector<DownloadTask> queue = home.queue();
    REQUIRE(queue.size() == 3);
    for (const DownloadTask& task : queue) CHECK(task.folder_id == "b");
}

TEST_CASE("batch-add of a file without URLs says so") {
    Home home;
    home.write();
    const fs::path file = home.temp.file(u8"urls.txt");
    std::ofstream(file) << "# only a comment\n";

    CHECK(home.run(command::BatchAdd{.file = pathText(file)}) == 0);
    CHECK(home.output == "No URLs found in file\n");
    CHECK(home.errors.empty());
}

TEST_CASE("batch-add without its file gives 1, and an unknown folder 3, and nothing is added") {
    Home home;
    const DownloadTask task = queuedTask();
    home.write({task});
    const std::string before = testing::readFile(home.directory.queueFile());
    const fs::path file = home.temp.file(u8"urls.txt");

    CHECK(home.run(command::BatchAdd{.file = pathText(file)}) == 1);
    CHECK(home.errors == "Error: File not found: " + pathText(file) + "\n");
    std::ofstream(file) << "http://host.test/a\n";
    CHECK(home.run(command::BatchAdd{.file = pathText(file), .folder = "none"}) == 3);
    CHECK(home.errors == "Error: unknown folder\n");
    CHECK(testing::readFile(home.directory.queueFile()) == before);
}

TEST_CASE("What only a daemon can do is refused, and nothing is changed") {
    Home home;
    const DownloadTask task = queuedTask();
    home.write({task});
    const std::string before = testing::readFile(home.directory.queueFile());

    CHECK(home.run(command::Add{.url = "http://host.test/a", .immediate = true}) == 3);
    CHECK(home.errors == "Error: --immediate requires a running daemon\n");
    CHECK(home.run(command::Start{.id = idOf(task)}) == 5);
    CHECK(home.errors.contains("--wait"));
    CHECK(home.run(command::StartAll{}) == 5);
    CHECK(testing::readFile(home.directory.queueFile()) == before);
}

TEST_CASE("wait without a daemon answers for a download that has ended, and else gives 5") {
    Home home;
    const DownloadTask pending = queuedTask();
    const DownloadTask paused = queuedTask("a", DownloadStatus::Paused);
    const DownloadTask failed = queuedTask("a", DownloadStatus::Error);
    const DownloadTask completed = queuedTask("a", DownloadStatus::Completed);
    home.write({pending, paused, failed, completed});

    CHECK(home.run(command::Wait{.id = idOf(pending)}) == 5);
    CHECK(home.errors.contains("no dwso daemon is running"));
    CHECK(home.run(command::Wait{.id = idOf(paused)}) == 7);
    CHECK(home.output == "Download paused\n");
    CHECK(home.run(command::Wait{.id = idOf(failed), .json = true}) == 6);
    CHECK(home.output.contains(R"("outcome": "failed")"));
    CHECK(home.run(command::Wait{.id = idOf(completed)}) == 0);
    CHECK(home.run(command::Wait{.id = Uuid::random().text()}) == 2);
}

TEST_CASE("A queue that does not load refuses changes of it and stays as it is") {
    Home home;
    home.write();
    const std::string queue = R"({"version": 2, "tasks": []})";
    REQUIRE(writeAtomic(home.directory.queueFile(), queue));

    CHECK(home.run(command::Add{.url = "http://host.test/a"}) == 1);
    CHECK(home.errors.ends_with("Error: queue.json must be fixed first; nothing was changed\n"));
    CHECK(home.run(command::Pause{.id = Uuid::random().text()}) == 1);
    CHECK(home.run(command::List{}) == 0);
    CHECK(home.output == "No downloads in queue.\n");
    // A setting needs the configuration only.
    CHECK(home.run(command::ConfigSet{.key = "download.max_concurrent", .value = "5"}) == 0);
    CHECK(testing::readFile(home.directory.queueFile()) == queue);
}

TEST_CASE("A configuration that does not load is reported and refuses changes, and stays as it is") {
    Home home;
    const std::string config = "[download]\nretry_count = = 1\n";
    REQUIRE(writeAtomic(home.directory.configFile(), config));
    REQUIRE(writeAtomic(home.directory.queueFile(), "no queue"));

    CHECK(home.run(command::List{}) == 0);
    CHECK(home.errors.contains("config.toml:2"));
    CHECK(home.errors.contains("commands that save are refused until config.toml is fixed."));
    CHECK(home.run(command::Add{.url = "http://host.test/a"}) == 1);
    CHECK(home.errors.ends_with("Error: config.toml must be fixed first; nothing was changed\n"));
    CHECK(home.run(command::ConfigSet{.key = "download.max_concurrent", .value = "5"}) == 1);
    CHECK(home.errors.ends_with("Error: config.toml must be fixed first; nothing was changed\n"));
    CHECK(testing::readFile(home.directory.configFile()) == config);
}

TEST_CASE("config set saves the setting and says so") {
    Home home;
    home.write();
    CHECK(home.run(command::ConfigSet{.key = "download.max_concurrent", .value = "5"}) == 0);
    CHECK(home.output == "Configuration updated: download.max_concurrent = 5\n");
    CHECK(testing::readFile(home.directory.configFile()).contains("max_concurrent = 5"));
    CHECK(home.run(command::ConfigSet{.key = "download.max_concurrent", .value = "many"}) == 3);
}

TEST_CASE("The values of credentials are kept in the queue and masked in what is written") {
    Home home;
    home.write();
    REQUIRE(home.run(command::Add{.url = "http://host.test/a",
                                  .headers = {"Cookie: sid=SECRET", "X-Plain: visible"},
                                  .quiet = true}) == 0);
    const std::string id = idOf(home.queue().front());
    CHECK(home.run(command::Modify{.id = id, .headers = {"Authorization: Bearer SECRET"}}) == 0);
    CHECK(home.output.contains("Authorization: <redacted>"));
    CHECK_FALSE(home.output.contains("SECRET"));
    CHECK(home.run(command::Status{.id = id, .json = true}) == 0);
    CHECK(home.output.contains("visible"));
    CHECK_FALSE(home.output.contains("SECRET"));
    CHECK(home.run(command::List{.json = true}) == 0);
    CHECK_FALSE(home.output.contains("SECRET"));
    CHECK(home.queue().front().headers.at("Cookie") == "sid=SECRET");
    CHECK(home.queue().front().headers.at("Authorization") == "Bearer SECRET");
    CHECK_FALSE(home.logged().contains("SECRET"));
}

TEST_CASE("The commands on a download change the queue and save it") {
    Home home;
    const DownloadTask first = queuedTask();
    const DownloadTask second = queuedTask();
    home.write({first, second});

    CHECK(home.run(command::Priority{.id = idOf(second), .set = 200}) == 0);
    CHECK(home.run(command::Move{.id = idOf(second), .to_top = true}) == 0);
    CHECK(home.queue().front().id == second.id);
    CHECK(home.queue().front().priority == 200);
    CHECK(home.run(command::Move{.id = idOf(second), .folder = "other"}) == 0);
    CHECK(home.run(command::Pause{.id = idOf(first)}) == 0);
    CHECK(home.output == "Paused download: file.bin\n");
    CHECK(home.run(command::PauseAll{}) == 0);
    CHECK(home.output == "Paused 0 download(s)\n");
    for (const DownloadTask& task : home.queue()) {
        if (task.id == first.id) CHECK(task.status == DownloadStatus::Paused);
        if (task.id == second.id) CHECK(task.folder_id == "b");
    }
    CHECK(home.run(command::Remove{.id = idOf(first)}) == 0);
    REQUIRE(home.queue().size() == 1);
    CHECK(home.queue().front().id == second.id);
}

TEST_CASE("A queue that cannot be saved gives 1 and no result") {
    Home home;
    home.write();
    home.on_queue_write = [&home](std::span<const DownloadTask>) {
        std::error_code ignored;
        fs::remove(home.directory.queueFile(), ignored);
        fs::create_directory(home.directory.queueFile(), ignored);
    };

    CHECK(home.run(command::Add{.url = "http://host.test/a"}) == 1);
    CHECK(home.errors.starts_with("Error: failed to save the queue: "));
    CHECK(home.output.empty());
}

TEST_CASE("start --wait downloads in this process until the download has completed") {
    Home home;
    const DownloadTask task = queuedTask();
    home.write({task});
    home.attempts->way = ScriptedAttempts::Way::Complete;

    CHECK(home.run(command::Start{.id = idOf(task), .wait = true}) == 0);
    CHECK(home.output.starts_with("Started download: file.bin\nMonitoring download progress...\n"));
    CHECK(home.output.ends_with("\nDownload completed\n"));
    CHECK(home.queue().empty());
    CHECK(home.logged().contains("download completed: file.bin ("));
}

TEST_CASE("start --wait gives 6 after the last retry, with a notice for each") {
    Home home;
    home.config.download.retry_count = 2;
    home.config.download.retry_delay_secs = 0;
    const DownloadTask task = queuedTask();
    home.write({task});
    home.attempts->way = ScriptedAttempts::Way::Fail;

    CHECK(home.run(command::Start{.id = idOf(task), .wait = true}) == 6);
    const size_t second = home.output.find("\nRetrying (attempt 2)...\n");
    const size_t third = home.output.find("\nRetrying (attempt 3)...\n");
    CHECK(second != std::string::npos);
    CHECK(third != std::string::npos);
    CHECK(second < third);
    CHECK_FALSE(home.output.contains("attempt 4"));
    CHECK(home.output.ends_with("\nDownload failed\n"));
    REQUIRE(home.queue().size() == 1);
    CHECK(home.queue().front().status == DownloadStatus::Error);
}

TEST_CASE("script disable without a daemon stores the switch and leaves the rest of config.toml") {
    Home home;
    home.config.download.user_agent = "agent";
    home.write();
    fs::create_directory(home.directory.path() / "scripts");
    std::ofstream(home.directory.path() / "scripts" / "a.js") << "";

    CHECK(home.run(command::ScriptDisable{.name = "a.js"}) == 0);

    CHECK(home.output == "Disabled script: a.js\nSaved. Takes effect the next time dwso starts.\n");
    Config expected = home.config;
    expected.scripts.files["a.js"] = false;
    ConfigFile file(home.directory.configFile(), pathText(home.temp.path()));
    CHECK(file.load() == expected);
}

TEST_CASE("script enable without a daemon is refused while config.toml does not load") {
    Home home;
    const std::string config = "[download]\nretry_count = = 1\n";
    REQUIRE(writeAtomic(home.directory.configFile(), config));

    CHECK(home.run(command::ScriptEnable{.name = "a.js"}) == 1);

    CHECK(home.errors.ends_with("Error: config.toml must be fixed first; nothing was changed\n"));
    CHECK(testing::readFile(home.directory.configFile()) == config);
}

TEST_CASE("start --wait runs the scripts, and list does not") {
    Home home;
    const DownloadTask task = queuedTask();
    home.write({task});
    fs::create_directory(home.directory.path() / "scripts");
    std::ofstream(home.directory.path() / "scripts" / "a.js") << "dwso.log('loaded');";
    home.attempts->way = ScriptedAttempts::Way::Complete;

    CHECK(home.run(command::List{}) == 0);
    CHECK_FALSE(home.logged().contains("[Script] a.js: loaded"));
    CHECK(home.run(command::Start{.id = idOf(task), .wait = true}) == 0);
    CHECK(home.logged().contains("[Script] a.js: loaded"));
}

}  // namespace
}  // namespace dwso
