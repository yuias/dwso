#include "session/controller.h"

#include <algorithm>
#include <asio/awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "base/file.h"
#include "base/paths.h"
#include "contract/event.h"
#include "contract/intent.h"
#include "contract/notice.h"
#include "contract/snapshot.h"
#include "engine/fake_attempts.h"
#include "engine/fake_hooks.h"
#include "model/config.h"
#include "model/settings.h"
#include "model/task.h"
#include "session/controller_fixture.h"
#include "support/test_server.h"

namespace dwso {
namespace {

using testing::ControllerFixture;
using testing::FakeAttempts;
using testing::Gate;
using testing::makeTask;
using testing::TestServer;
using testing::until;
using namespace std::chrono_literals;

// Holds the intent that selects the folder `held` at the gate.
void holdSelection(ControllerFixture& fixture, Gate& gate) {
    fixture.options.before_intent = [&gate](const Intent& intent) -> asio::awaitable<void> {
        const auto* selected = std::get_if<intent::SelectFolder>(&intent);
        if (selected && selected->folder == "held") co_await gate.wait();
    };
}

TEST_CASE("the first event is a snapshot, and the default folder is selected") {
    ControllerFixture fixture;
    fixture.start();
    until([&] { return fixture.eventCount() > 0; });

    const auto first = fixture.awaitSnapshot();
    CHECK(first->folders.size() == 2);
    CHECK(fixture.selected() == std::vector<std::string>{"a"});
}

TEST_CASE("a snapshot that equals the last one is not sent") {
    ControllerFixture fixture;
    const DownloadTask task = makeTask();
    fixture.start({task});
    fixture.awaitSnapshot();

    const size_t built = fixture.builds;
    fixture.controller->send(intent::SelectFolder{.folder = "b"});
    until([&] { return fixture.builds > built; });
    fixture.controller->send(intent::Focus{.id = task.id});
    const auto focused = fixture.awaitSnapshot([](const Snapshot& snapshot) { return snapshot.focused.has_value(); });

    CHECK(focused->focused->task.id == task.id);
    CHECK(fixture.snapshots().size() == 2);
}

TEST_CASE("an intent that waits holds back those after it") {
    ControllerFixture fixture;
    Gate gate;
    holdSelection(fixture, gate);
    fixture.start();

    fixture.controller->send(intent::SelectFolder{.folder = "held"});
    fixture.controller->send(intent::SelectFolder{.folder = "b"});
    until([&] { return fixture.onEngine([&gate](Downloads&) { return gate.waiting(); }); });
    fixture.onEngine([&gate](Downloads&) {
        gate.open();
        return 0;
    });

    until([&] { return fixture.selected().size() == 3; });
    CHECK(fixture.selected() == std::vector<std::string>{"a", "held", "b"});
}

TEST_CASE("stop does not wait for an intent that does not end, which then does nothing more") {
    ControllerFixture fixture;
    Gate gate;
    holdSelection(fixture, gate);
    fixture.options.stop_limit = 50ms;
    fixture.start();
    fixture.awaitSnapshot();
    fixture.controller->send(intent::SelectFolder{.folder = "held"});
    until([&] { return fixture.onEngine([&gate](Downloads&) { return gate.waiting(); }); });

    fixture.controller->stop();
    CHECK(fixture.logged() == std::vector<std::string>{"1 request(s) of the window were not run to the end"});
    const size_t events = fixture.eventCount();

    fixture.controller->send(intent::SelectFolder{.folder = "b"});
    fixture.onEngine([&gate](Downloads&) {
        gate.open();
        return 0;
    });
    // Ends the engine thread, so that all that could still happen has happened.
    fixture.engine->shutdown();
    CHECK(fixture.selected() == std::vector<std::string>{"a"});
    CHECK(fixture.eventCount() == events);
    fixture.controller.reset();
    fixture.engine.reset();
}

TEST_CASE("the texts follow the language and the files that replace single ones") {
    ControllerFixture fixture;
    std::filesystem::create_directory(fixture.temp.path() / "locales");
    std::ofstream(fixture.temp.path() / "locales" / "en.toml") << "gui-search-history = \"Find\"\n";
    std::ofstream(fixture.temp.path() / "locales" / "ja.toml") << "gui-search-history = \"Sagasu\"\n";
    fixture.start();
    const auto english = fixture.awaitSnapshot();
    CHECK(english->translator->text("gui-search-history") == "Find");

    REQUIRE(fixture.engine->run([](Downloads& downloads) -> asio::awaitable<void> {
        // The snapshot that is waited for below shows that it was saved.
        static_cast<void>(co_await downloads.updateConfig([](Config& config) -> std::expected<void, ConfigError> {
            config.general.language = "ja";
            return {};
        }));
    }));
    fixture.awaitSnapshot(
            [](const Snapshot& snapshot) { return snapshot.translator->text("gui-search-history") == "Sagasu"; });
}

// Waits for the notice and gives it.
Notice awaitNotice(ControllerFixture& fixture) {
    std::optional<Notice> notice;
    until([&] {
        const std::scoped_lock lock(fixture.mutex);
        for (const UiEvent& event : fixture.events) {
            if (const auto* noticed = std::get_if<ui_event::Noticed>(&event)) notice = noticed->notice;
        }
        return notice.has_value();
    });
    return *notice;
}

TEST_CASE("a paste adds its links, and tells what it added") {
    ControllerFixture fixture;
    fixture.start();

    fixture.controller->send(intent::Register{.input = PastedData{.text = "http://host.test/a.bin"}, .folder = "b"});

    const Notice notice = awaitNotice(fixture);
    REQUIRE(std::holds_alternative<notice::Added>(notice));
    CHECK(std::get<notice::Added>(notice).summary.added == 1);
    fixture.awaitSnapshot([](const Snapshot& snapshot) { return snapshot.folders.at(1).rows.size() == 1; });
}

// A download of the folder `a`, which puts its files into a directory for each day.
DownloadTask datedDownload(ControllerFixture& fixture) {
    fixture.config.folders["a"].auto_date_directory = true;
    DownloadTask task = makeTask();
    task.save_path = fixture.config.folders["a"].save_path;
    return task;
}

TEST_CASE("an intent that is sent while a dropped file is read runs before what the file gives") {
    ControllerFixture fixture;
    const std::filesystem::path file = fixture.temp.path() / "links.txt";
    std::ofstream(file) << "http://host.test/dropped.bin\n";
    // After the fixture, so that the thread for files goes on also when a check fails.
    std::promise<void> release;
    fixture.start();
    // The first snapshot reads the texts on that thread.
    fixture.awaitSnapshot();
    fixture.onEngine([&fixture, held = release.get_future().share()](Downloads&) {
        fixture.engine->files().post([held] { held.wait(); });
        return 0;
    });

    fixture.controller->send(intent::Register{.input = DroppedData{.paths = {file}}, .folder = "b"});
    fixture.controller->send(
            intent::Register{.input = PastedData{.text = "http://host.test/pasted.bin"}, .folder = "b"});

    fixture.awaitSnapshot([](const Snapshot& snapshot) { return snapshot.folders.at(1).rows.size() == 1; });
    release.set_value();
    const auto both =
            fixture.awaitSnapshot([](const Snapshot& snapshot) { return snapshot.folders.at(1).rows.size() == 2; });
    CHECK(both->folders.at(1).rows.at(0).url == "http://host.test/pasted.bin");
    CHECK(both->folders.at(1).rows.at(1).url == "http://host.test/dropped.bin");
}

TEST_CASE("the folder that is opened is the one of the file") {
    ControllerFixture fixture;
    const DownloadTask task = datedDownload(fixture);
    const std::filesystem::path directory = saveDirectory(fixture.config, task);
    std::filesystem::create_directories(directory);
    std::optional<std::filesystem::path> opened;
    fixture.options.open_folder = [&](const std::filesystem::path& folder) {
        const std::scoped_lock lock(fixture.mutex);
        opened = folder;
        return true;
    };
    fixture.start({task});

    fixture.controller->send(intent::OpenFolder{.id = task.id});

    until([&] {
        const std::scoped_lock lock(fixture.mutex);
        return opened.has_value();
    });
    fixture.controller->stop();
    CHECK(samePath(*opened, directory));
}

TEST_CASE("a folder that is not there is not opened, and this is told") {
    ControllerFixture fixture;
    const DownloadTask task = datedDownload(fixture);
    fixture.options.open_folder = [](const std::filesystem::path&) { return true; };
    fixture.start({task});

    fixture.controller->send(intent::OpenFolder{.id = task.id});

    const Notice notice = awaitNotice(fixture);
    REQUIRE(std::holds_alternative<notice::OpenFailed>(notice));
    CHECK(std::get<notice::OpenFailed>(notice).path == pathText(saveDirectory(fixture.config, task)));
}

TEST_CASE("an operation that resumes after stop does nothing more") {
    ControllerFixture fixture;
    // The delete waits for the run to end, which does not happen before the stop.
    fixture.config.download.claim_wait_ms = 600'000;
    fixture.options.stop_limit = 50ms;
    fixture.attempts->stubborn = true;
    const DownloadTask task = makeTask();
    fixture.start({task});
    fixture.controller->send(intent::Toggle{.targets = {task.id}});
    until([&] { return fixture.onEngine([&](Downloads&) { return fixture.attempts->running(task.id) != nullptr; }); });
    // When the intent after the start has run, the start has ended with its save.
    fixture.controller->send(intent::SelectFolder{.folder = "b"});
    until([&] { return fixture.selected().size() == 2; });
    fixture.controller->send(intent::Delete{.targets = {task.id}});

    fixture.controller->stop();
    CHECK(fixture.logged() == std::vector<std::string>{"1 request(s) of the window were not run to the end"});
    const size_t events = fixture.eventCount();
    fixture.onEngine([&](Downloads&) {
        FakeAttempts::Call* call = fixture.attempts->running(task.id);
        call->result = AttemptResult{};
        call->wake.cancel();
        return 0;
    });
    until([&] { return fixture.onEngine([&](Downloads& downloads) { return !downloads.task(task.id); }); });

    // The delete has resumed by now: it would have put the download into History.
    CHECK(fixture.onEngine([](Downloads& downloads) { return downloads.history().empty(); }));
    CHECK(fixture.eventCount() == events);
}

// The answers to previews that have arrived.
std::vector<ui_event::Previewed> previews(ControllerFixture& fixture) {
    const std::scoped_lock lock(fixture.mutex);
    std::vector<ui_event::Previewed> found;
    for (const UiEvent& event : fixture.events) {
        if (const auto* answer = std::get_if<ui_event::Previewed>(&event)) found.push_back(*answer);
    }
    return found;
}

TEST_CASE("a newer preview takes the place of the one before, which is not answered") {
    TestServer server;
    server.serve("/old.bin", {.size = 10});
    server.serve("/new.bin", {.size = 20});
    ControllerFixture fixture;
    Gate gate;
    holdSelection(fixture, gate);
    fixture.start();
    // Held back, so that both are run one right after the other.
    fixture.controller->send(intent::SelectFolder{.folder = "held"});
    fixture.controller->send(intent::Preview{.request = 1, .url = server.url("/old.bin"), .folder = "a"});
    fixture.controller->send(intent::Preview{.request = 2, .url = server.url("/new.bin"), .folder = "a"});
    until([&] { return fixture.onEngine([&gate](Downloads&) { return gate.waiting(); }); });
    fixture.onEngine([&gate](Downloads&) {
        gate.open();
        return 0;
    });

    until([&] { return !previews(fixture).empty(); });
    fixture.controller->stop();
    fixture.engine->shutdown();

    const auto answers = previews(fixture);
    REQUIRE(answers.size() == 1);
    CHECK(answers[0].request == 2);
    REQUIRE(answers[0].result);
    CHECK(answers[0].result->size == 20);
    fixture.controller.reset();
    fixture.engine.reset();
}

TEST_CASE("a preview asks as a download of its folder would, with the referrer") {
    TestServer server;
    server.serve("/file.bin", {.size = 10});
    ControllerFixture fixture;
    fixture.config.folders["b"].user_agent = "Folder/1.0";
    fixture.start();

    fixture.controller->send(intent::Preview{
            .request = 1, .url = server.url("/file.bin"), .referrer = "http://host.test/p", .folder = "b"});
    until([&] { return !previews(fixture).empty(); });

    const auto requests = server.requests();
    REQUIRE(requests.size() == 1);
    CHECK(requests[0].header("User-Agent") == "Folder/1.0");
    CHECK(requests[0].header("Referer") == "http://host.test/p");
}

TEST_CASE("stop ends a preview that has no answer, which is then not told") {
    TestServer server;
    server.serveRaw("/silent", "", true);
    ControllerFixture fixture;
    fixture.start();
    fixture.controller->send(intent::Preview{.request = 1, .url = server.url("/silent"), .folder = "a"});
    until([&] { return !server.requests().empty(); });

    fixture.controller->stop();
    fixture.engine->shutdown();

    CHECK(previews(fixture).empty());
    CHECK(fixture.logged().empty());
    fixture.controller.reset();
    fixture.engine.reset();
}

TEST_CASE("an add of a range gives a download for each number, each with the referrer") {
    ControllerFixture fixture;
    fixture.start();

    fixture.controller->send(intent::Add{
            .url = "http://host.test/part[1-3].zip", .referrer = "http://host.test/p", .expand = true, .folder = "b"});

    fixture.awaitSnapshot([](const Snapshot& snapshot) { return snapshot.folders.at(1).rows.size() == 3; });
    const auto tasks = fixture.onEngine([](Downloads& downloads) { return downloads.tasks("b"); });
    CHECK(tasks.at(0).url == "http://host.test/part1.zip");
    CHECK(tasks.at(2).url == "http://host.test/part3.zip");
    for (const DownloadTask& task : tasks) {
        CHECK(task.headers == std::map<std::string, std::string>{{"Referer", "http://host.test/p"}});
    }
}

TEST_CASE("an add that takes no range queues the text as it is") {
    ControllerFixture fixture;
    fixture.start();

    fixture.controller->send(intent::Add{.url = "http://host.test/part[1-3].zip", .folder = "b"});

    const auto snapshot =
            fixture.awaitSnapshot([](const Snapshot& shown) { return !shown.folders.at(1).rows.empty(); });
    REQUIRE(snapshot->folders.at(1).rows.size() == 1);
    CHECK(snapshot->folders.at(1).rows[0].url == "http://host.test/part[1-3].zip");
}

TEST_CASE("a request to quit is given back to the window") {
    ControllerFixture fixture;
    fixture.start();

    fixture.controller->send(intent::Quit{});

    until([&] {
        const std::scoped_lock lock(fixture.mutex);
        return std::ranges::any_of(fixture.events,
                                   [](const UiEvent& event) { return std::holds_alternative<ui_event::Quit>(event); });
    });
}

// The first event of a kind that arrives.
template <class T>
T awaitEvent(ControllerFixture& fixture) {
    std::optional<T> found;
    until([&] {
        const std::scoped_lock lock(fixture.mutex);
        for (const UiEvent& event : fixture.events) {
            if (const T* one = std::get_if<T>(&event)) {
                found = *one;
                return true;
            }
        }
        return false;
    });
    return *found;
}

TEST_CASE("opening the settings gives the configuration and the script files") {
    ControllerFixture fixture;
    std::filesystem::create_directory(fixture.temp.path() / "scripts");
    std::ofstream(fixture.temp.path() / "scripts" / "rename.js") << "\n";
    fixture.start();

    fixture.controller->send(intent::OpenSettings{});

    const auto read = awaitEvent<ui_event::SettingsRead>(fixture);
    CHECK(read.config.folders.size() == 2);
    CHECK(read.script_files == std::vector<std::string>{"rename.js"});
}

TEST_CASE("a draft that is applied is answered before the notice of a restart") {
    ControllerFixture fixture;
    fixture.start();
    fixture.controller->send(intent::OpenSettings{});
    const Config original = awaitEvent<ui_event::SettingsRead>(fixture).config;
    Config draft = original;
    draft.download.retry_count = 5;

    fixture.controller->send(intent::ApplySettings{.request = 4, .original = original, .draft = draft});

    const Notice notice = awaitNotice(fixture);
    REQUIRE(std::holds_alternative<notice::RestartRequired>(notice));
    CHECK(fixture.onEngine([](Downloads& downloads) { return downloads.config().download.retry_count; }) == 5);
    const std::scoped_lock lock(fixture.mutex);
    const auto answer = std::ranges::find_if(fixture.events, [](const UiEvent& event) {
        return std::holds_alternative<ui_event::SettingsApplied>(event);
    });
    const auto noticed = std::ranges::find_if(
            fixture.events, [](const UiEvent& event) { return std::holds_alternative<ui_event::Noticed>(event); });
    REQUIRE(answer != fixture.events.end());
    CHECK(answer < noticed);
    CHECK(std::get<ui_event::SettingsApplied>(*answer).request == 4);
    CHECK_FALSE(std::get<ui_event::SettingsApplied>(*answer).refusal);
}

TEST_CASE("a draft that is refused is answered with why, and nothing is saved") {
    ControllerFixture fixture;
    fixture.start();
    fixture.controller->send(intent::OpenSettings{});
    const Config original = awaitEvent<ui_event::SettingsRead>(fixture).config;
    Config draft = original;
    draft.download.default_directory.clear();

    fixture.controller->send(intent::ApplySettings{.request = 1, .original = original, .draft = draft});

    const auto answer = awaitEvent<ui_event::SettingsApplied>(fixture);
    REQUIRE(answer.refusal);
    CHECK(answer.refusal->refusal.kind == Refusal::Kind::EmptyDefaultDirectory);
    CHECK(fixture.onEngine([](Downloads& downloads) { return downloads.config(); }) == original);
}

TEST_CASE("a second new folder is named folder_2") {
    ControllerFixture fixture;
    fixture.start();

    fixture.controller->send(intent::CreateFolder{});
    fixture.controller->send(intent::CreateFolder{});

    fixture.awaitSnapshot([](const Snapshot& snapshot) { return snapshot.folders.size() == 4; });
    const Config config = fixture.onEngine([](Downloads& downloads) { return downloads.config(); });
    const auto first = awaitEvent<ui_event::FolderCreated>(fixture);
    CHECK(config.folders.at(first.id).name == "folder_1");
    CHECK(config.folders.at(first.id).save_path == config.download.default_directory);
    CHECK(folderIdByName(config, "folder_2"));
}

TEST_CASE("a deleted folder is told") {
    ControllerFixture fixture;
    fixture.start();

    fixture.controller->send(intent::DeleteFolder{.folder = "b"});

    CHECK(awaitEvent<ui_event::FolderDeleted>(fixture).id == "b");
}

TEST_CASE("a reload reads a changed override of a text, and gives the settings") {
    ControllerFixture fixture;
    fixture.start();
    fixture.awaitSnapshot();
    std::filesystem::create_directory(fixture.temp.path() / "locales");
    std::ofstream(fixture.temp.path() / "locales" / "en.toml") << "gui-search-history = \"Find\"\n";

    fixture.controller->send(intent::ReloadConfig{});

    CHECK(std::holds_alternative<notice::ConfigReloaded>(awaitNotice(fixture)));
    awaitEvent<ui_event::SettingsRead>(fixture);
    fixture.awaitSnapshot(
            [](const Snapshot& snapshot) { return snapshot.translator->text("gui-search-history") == "Find"; });
}

TEST_CASE("a reload while a download has a run is refused") {
    ControllerFixture fixture;
    const DownloadTask task = makeTask();
    fixture.start({task});
    fixture.controller->send(intent::Toggle{.targets = {task.id}});

    fixture.controller->send(intent::ReloadConfig{});

    const Notice notice = awaitNotice(fixture);
    REQUIRE(std::holds_alternative<notice::Failed>(notice));
    CHECK(std::get<notice::Failed>(notice).refusal.kind == Refusal::Kind::ReloadWhileActive);
}

TEST_CASE("reloading the scripts where none run is refused") {
    ControllerFixture fixture;
    fixture.start();

    fixture.controller->send(intent::ReloadScripts{});

    const Notice notice = awaitNotice(fixture);
    REQUIRE(std::holds_alternative<notice::Failed>(notice));
    CHECK(std::get<notice::Failed>(notice).refusal.kind == Refusal::Kind::ScriptsDisabled);
}

TEST_CASE("reloading the scripts says that they are reloaded") {
    ControllerFixture fixture;
    fixture.hooks = std::make_shared<testing::FakeHooks>();
    fixture.start();

    fixture.controller->send(intent::ReloadScripts{});

    CHECK(std::holds_alternative<notice::ScriptsReloaded>(awaitNotice(fixture)));
}

}  // namespace
}  // namespace dwso
