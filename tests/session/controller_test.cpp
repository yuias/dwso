#include "session/controller.h"

#include <asio/awaitable.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>
#include <vector>

#include "contract/intent.h"
#include "contract/snapshot.h"
#include "engine/fake_attempts.h"
#include "model/config.h"
#include "model/task.h"
#include "session/controller_fixture.h"

namespace dwso {
namespace {

using testing::ControllerFixture;
using testing::Gate;
using testing::makeTask;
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

}  // namespace
}  // namespace dwso
