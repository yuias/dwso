// The commands on config.toml and queue.json, called in this process on a config directory of the test.

#include "cli/file_commands.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "base/file.h"
#include "base/uuid.h"
#include "cli/arguments.h"
#include "cli/engine_fixture.h"
#include "model/config.h"
#include "model/config_file.h"
#include "model/queue_file.h"
#include "model/task.h"

namespace dwso {
namespace {

using testing::queuedTask;
using testing::readFile;
namespace fs = std::filesystem;

struct Home : testing::CliHome {
    CommandResult run(const Command& command) {
        return runFileCommand(command,
                              {.config_dir = directory, .default_directory = pathText(temp.path() / "downloads")});
    }

    fs::path downloads() const { return temp.path() / "downloads"; }

    // A file in the download directory.
    fs::path downloaded(std::string_view name, std::string_view bytes) const {
        fs::create_directory(downloads());
        const fs::path path = downloads() / pathFromText(name);
        std::ofstream(path, std::ios::binary) << bytes;
        return path;
    }

    // A file beside the config directory's own, such as one to import.
    std::string input(std::u8string_view name, std::string_view text) const {
        const fs::path path = temp.file(name);
        std::ofstream(path, std::ios::binary) << text;
        return pathText(path);
    }

    // A download with a part of five bytes under this name in the download directory.
    DownloadTask partTask(const std::string& name) const {
        DownloadTask task = queuedTask("a", DownloadStatus::Paused);
        task.filename = name;
        task.save_path = pathText(downloads());
        task.filename_settled = true;
        task.downloaded = 5;
        task.size = 10;
        task.etag = "\"abc\"";
        return task;
    }

    CommandResult importQueue(const std::vector<DownloadTask>& tasks) {
        return run(command::ImportQueue{.input = input(u8"取込.json", encodeQueue(tasks))});
    }

    std::string configBytes() const { return readFile(directory.configFile()); }
    std::string queueBytes() const { return readFile(directory.queueFile()); }

    Config savedConfig() const {
        const auto saved = decodeConfig(configBytes(), "config.toml", "unused");
        REQUIRE(saved);
        return *saved;
    }
};

DownloadTask recordOf(const std::vector<DownloadTask>& tasks, Uuid id) {
    for (const DownloadTask& task : tasks) {
        if (task.id == id) return task;
    }
    FAIL("no such record");
    return {};
}

bool keptPart(const DownloadTask& task) { return task.filename_settled && task.downloaded == 5 && task.etag; }
bool forgotPart(const DownloadTask& task) {
    return !task.filename_settled && task.downloaded == 0 && !task.size && !task.etag;
}

TEST_CASE("The default folder of the current configuration takes the place of the incoming one") {
    Config current = defaultConfig("d");
    current.folders["old"] = {.name = "default", .max_concurrent = 2};
    const auto incoming = [](const std::string& key) {
        Config next = defaultConfig("d");
        next.folders[key] = {.name = "default", .max_concurrent = 1};
        next.folders["extra"] = {.name = "extra"};
        return next;
    };

    Config other_key = incoming("new");
    CHECK(carryDefaultFolder(false, &current, other_key) == "Default folder: kept old");
    REQUIRE(other_key.folders.size() == 2);
    CHECK(other_key.folders.at("old").max_concurrent == 2);
    CHECK(other_key.folders.contains("extra"));

    Config same_key = incoming("old");
    carryDefaultFolder(false, &current, same_key);
    CHECK(same_key.folders.size() == 2);
    CHECK(same_key.folders.at("old").max_concurrent == 2);
}

TEST_CASE("The incoming configuration is written as it is when nothing is kept") {
    Config current = defaultConfig("d");
    current.folders["old"] = {.name = "default"};
    Config next = defaultConfig("d");
    next.folders["new"] = {.name = "default"};
    const Config incoming = next;

    CHECK(carryDefaultFolder(true, &current, next) == "Default folder: replaced");
    CHECK(carryDefaultFolder(false, nullptr, next)
                  .starts_with("Default folder: replaced (the current config.toml did not load"));
    const Config none = defaultConfig("d");
    CHECK(carryDefaultFolder(false, &none, next)
                  .starts_with("Default folder: replaced (the current configuration has none"));
    CHECK(next == incoming);
}

TEST_CASE("import config changes nothing when the merged result does not validate") {
    Home home;
    home.config.folders["a"].scripts_enabled = true;
    home.write();
    const std::string before = home.configBytes();
    const std::string file = home.input(u8"noscripts.toml", "[scripts]\nenabled = false\n");

    const CommandResult refused = home.run(command::ImportConfig{.input = file, .default_folder = "keep"});
    CHECK(refused.code == 3);
    CHECK(refused.output.empty());
    CHECK(refused.errors.contains("cannot enable scripts"));
    CHECK(home.configBytes() == before);

    CHECK(home.run(command::ImportConfig{.input = file, .default_folder = "replace"}).code == 0);
    CHECK_FALSE(home.savedConfig().scripts.enabled);
}

TEST_CASE("An imported download takes up its part when the file has exactly its bytes") {
    Home home;
    home.write();
    const fs::path part = home.downloaded("part.bin", "12345");
    const DownloadTask task = home.partTask("part.bin");

    CHECK(home.importQueue({task}).code == 0);
    CHECK(keptPart(recordOf(home.queue(), task.id)));
    CHECK(readFile(part) == "12345");
}

TEST_CASE("An imported download forgets its part when the file has another size") {
    Home home;
    home.write();
    const fs::path unrelated = home.downloaded("part.bin", "1234567");
    const DownloadTask task = home.partTask("part.bin");

    CHECK(home.importQueue({task}).code == 0);
    CHECK(forgotPart(recordOf(home.queue(), task.id)));
    CHECK(readFile(unrelated) == "1234567");
}

TEST_CASE("An imported download forgets its part when there is no file") {
    Home home;
    home.write();
    const DownloadTask task = home.partTask("part.bin");

    CHECK(home.importQueue({task}).code == 0);
    CHECK(forgotPart(recordOf(home.queue(), task.id)));
    CHECK_FALSE(fs::exists(home.downloads() / "part.bin"));
}

TEST_CASE("An imported download with nothing downloaded does not take an empty file") {
    Home home;
    home.write();
    home.downloaded("part.bin", "");
    DownloadTask task = home.partTask("part.bin");
    task.downloaded = 0;

    CHECK(home.importQueue({task}).code == 0);
    CHECK(forgotPart(recordOf(home.queue(), task.id)));
}

TEST_CASE("An imported download forgets its part when a record of the queue has taken the name") {
    Home home;
    DownloadTask holder = home.partTask("PART.bin");
    holder.url = "http://host.test/other.bin";
    home.write({holder});
    const fs::path part = home.downloaded("part.bin", "12345");
    const DownloadTask task = home.partTask("part.bin");

    CHECK(home.importQueue({task}).code == 0);
    CHECK(forgotPart(recordOf(home.queue(), task.id)));
    CHECK(recordOf(home.queue(), holder.id) == holder);
    CHECK(readFile(part) == "12345");
}

TEST_CASE("Two imported downloads of one name both forget their part") {
    Home home;
    home.write();
    home.downloaded("part.bin", "12345");
    const DownloadTask first = home.partTask("part.bin");
    const DownloadTask second = home.partTask("part.bin");

    CHECK(home.importQueue({first, second}).code == 0);
    CHECK(forgotPart(recordOf(home.queue(), first.id)));
    CHECK(forgotPart(recordOf(home.queue(), second.id)));
}

TEST_CASE("An imported name that would leave its directory is made a name in it") {
    Home home;
    home.write();
    const DownloadTask task = home.partTask("..\\..\\outside.bin");

    CHECK(home.importQueue({task}).code == 0);
    const std::string name = recordOf(home.queue(), task.id).filename;
    CHECK_FALSE(name.contains('\\'));
    CHECK(name.ends_with("outside.bin"));
}

TEST_CASE("manager-state and folder-slots count a download that the file has as running") {
    Home home;
    home.write({queuedTask("a", DownloadStatus::Downloading), queuedTask("a")});

    const CommandResult state = home.run(command::DebugManagerState{.json = true});
    CHECK(state.output.contains(R"("active_downloads": 1)"));
    const CommandResult slots = home.run(command::DebugFolderSlots{});
    CHECK(slots.output.contains("Folder: a (Total: 2, Active: 1)"));
}

TEST_CASE("clear removes an interrupted download as a paused one, and no other record changes") {
    Home home;
    const DownloadTask interrupted = queuedTask("a", DownloadStatus::Downloading);
    const DownloadTask other = queuedTask("b", DownloadStatus::Downloading);
    home.write({interrupted, other});

    CHECK(home.run(command::Clear{.status = "paused", .folder = "default"}).output == "Removed 1 download(s)\n");
    const std::vector<DownloadTask> queue = home.queue();
    REQUIRE(queue.size() == 1);
    CHECK(queue[0] == other);
}

TEST_CASE("export queue writes a running download as paused and leaves the queue alone") {
    Home home;
    home.write({queuedTask("a", DownloadStatus::Downloading)});
    const std::string before = home.queueBytes();
    const std::string file = pathText(home.temp.file(u8"書出.json"));

    CHECK(home.run(command::ExportQueue{.output = file}).code == 0);
    const auto exported = decodeQueue(readFile(pathFromText(file)), file);
    REQUIRE(exported);
    REQUIRE(exported->size() == 1);
    CHECK((*exported)[0].status == DownloadStatus::Paused);
    CHECK(home.queueBytes() == before);
}

TEST_CASE("export config writes the header values as they are") {
    Home home;
    home.config.folders["a"].default_headers["Cookie"] = "sid=SECRET";
    home.write();
    const std::string file = pathText(home.temp.file(u8"書出.toml"));

    CHECK(home.run(command::ExportConfig{.output = file}).code == 0);
    CHECK(readFile(pathFromText(file)).contains("sid=SECRET"));
    CHECK_FALSE(home.run(command::ConfigShow{}).output.contains("SECRET"));
}

TEST_CASE("A queue that does not load is left as it is by every command that would write it") {
    Home home;
    home.write();
    const std::string broken = R"({"version": 2, "tasks": []})";
    REQUIRE(writeAtomic(home.directory.queueFile(), broken));
    const std::string config = home.configBytes();
    const std::string imported = home.input(u8"取込.json", encodeQueue(std::vector{queuedTask()}));

    const std::vector<Command> commands{command::Clear{.status = "pending"}, command::FolderDelete{.id = "other"},
                                        command::ImportQueue{.input = imported}, command::TestGenerateTasks{.count = 1},
                                        command::TestResetQueue{}};
    for (const Command& command : commands) {
        const CommandResult result = home.run(command);
        CHECK(result.code == 1);
        CHECK(result.output.empty());
        CHECK(result.warnings.starts_with("Warning: "));
        CHECK(result.errors == "Error: queue.json must be fixed first; nothing was changed\n");
    }
    CHECK(home.queueBytes() == broken);
    CHECK(home.configBytes() == config);
}

TEST_CASE("A configuration that does not load is left as it is") {
    Home home;
    const std::string broken = "[download]\nretry_count = = 1\n";
    REQUIRE(writeAtomic(home.directory.configFile(), broken));
    const fs::path made = home.temp.file(u8"made");

    const std::vector<Command> commands{command::FolderCreate{.id = "new", .path = pathText(made)},
                                        command::FolderConfig{.id = "default", .set = "max_concurrent=1"},
                                        command::FolderDelete{.id = "default"},
                                        command::ExportConfig{.output = pathText(home.temp.file(u8"out.toml"))}};
    for (const Command& command : commands) CHECK(home.run(command).code == 1);
    CHECK(home.configBytes() == broken);
    CHECK_FALSE(fs::exists(made));
    CHECK_FALSE(fs::exists(home.temp.file(u8"out.toml")));
}

TEST_CASE("A refused argument changes neither file") {
    Home home;
    home.write({queuedTask()});
    const std::string config = home.configBytes();
    const std::string queue = home.queueBytes();
    const std::string not_a_queue = home.input(u8"取込.json", "not json");
    const std::string settings = home.input(u8"in.toml", "[download]\nretry_count = 8\n");

    CHECK(home.run(command::Clear{.status = "pending,downloading"}).code == 3);
    CHECK(home.run(command::Clear{.status = "pending", .folder = "none"}).code == 3);
    CHECK(home.run(command::FolderDelete{.id = "default"}).code == 3);
    CHECK(home.run(command::FolderDelete{.id = "none"}).code == 2);
    CHECK(home.run(command::FolderConfig{.id = "default", .set = "max_concurrent=99"}).code == 3);
    CHECK(home.run(command::ImportQueue{.input = not_a_queue}).code == 3);
    CHECK(home.run(command::ImportConfig{.input = settings, .default_folder = "both"}).code == 3);
    CHECK(home.run(command::TestResetConfig{.default_folder = "KEEP"}).code == 3);
    CHECK(home.run(command::TestGenerateTasks{.count = 1, .folder = "none"}).code == 3);
    CHECK(home.configBytes() == config);
    CHECK(home.queueBytes() == queue);
}

TEST_CASE("folder delete removes the downloads of the folder and leaves their files") {
    Home home;
    const DownloadTask kept = queuedTask("a");
    home.write({kept, queuedTask("b"), queuedTask("b")});
    const fs::path file = home.downloaded("file.bin", "12345");

    const CommandResult deleted = home.run(command::FolderDelete{.id = "other"});
    CHECK(deleted.code == 0);
    CHECK(deleted.output.starts_with("Deleted folder: other\nRemoved 2 download(s) from the queue\n"));
    CHECK_FALSE(home.savedConfig().folders.contains("b"));
    const std::vector<DownloadTask> queue = home.queue();
    REQUIRE(queue.size() == 1);
    CHECK(queue[0].id == kept.id);
    CHECK(readFile(file) == "12345");
}

TEST_CASE("debug validate-config names a file in the place of the scripts directory, and no missing one") {
    Home home;
    home.write();
    fs::create_directory(home.downloads());

    CHECK(home.run(command::DebugValidateConfig{}).code == 0);
    std::ofstream(home.directory.path() / "scripts") << "not a directory";
    const CommandResult refused = home.run(command::DebugValidateConfig{});

    CHECK(refused.code == 1);
    CHECK(refused.output.contains("Scripts directory is not a directory: " +
                                  pathText(home.directory.path() / "scripts")));
}

}  // namespace
}  // namespace dwso
