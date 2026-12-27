#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <expected>
#include <ftxui/screen/screen.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/error.h"
#include "contract/event.h"
#include "contract/intent.h"
#include "contract/notice.h"
#include "contract/snapshot.h"
#include "support/mock_data.h"
#include "tui/loop.h"
#include "tui/screen_fixture.h"

// The loop over a port that wakes it as a script says. Nothing waits, and the time is what the script lets pass.

namespace dwso::tui_test {
namespace {

using std::chrono::milliseconds;

// One wake-up and what is there at it.
struct Step {
    TuiPort::Woke woke = TuiPort::Woke::TimeOut;
    std::vector<UiEvent> events{};
    std::u16string input{};
    std::optional<Error> failure{};             // of read()
    std::optional<std::pair<int, int>> size{};  // from then on
    milliseconds after{0};                      // that pass before it
};

class ScriptedPort : public TuiPort {
public:
    explicit ScriptedPort(std::vector<Step> script) : steps(std::move(script)) {}

    // Stop when the script has ended.
    Woke wait(std::optional<milliseconds> limit) override {
        limits.push_back(limit);
        if (taken == steps.size()) return Woke::Stop;
        const Step& step = steps[taken++];
        time_ += step.after;
        if (step.size) size_ = *step.size;
        return step.woke;
    }
    std::vector<UiEvent> takeEvents() override { return steps[taken - 1].events; }
    std::expected<std::u16string, Error> read() override {
        const Step& step = steps[taken - 1];
        if (step.failure) return std::unexpected(*step.failure);
        return step.input;
    }
    std::pair<int, int> size() override { return size_; }
    void write(std::string_view frame) override {
        frames.emplace_back(frame);
        waits_before.push_back(limits.size());
    }
    std::chrono::steady_clock::time_point now() override { return time_; }

    std::vector<Step> steps;
    size_t taken = 0;
    std::vector<std::optional<milliseconds>> limits{};  // of each wait
    std::vector<std::string> frames{};
    std::vector<size_t> waits_before{};  // for each frame

private:
    std::chrono::steady_clock::time_point time_{};
    std::pair<int, int> size_{120, 40};
};

UiEvent shown(const Snapshot& snapshot) {
    return ui_event::SnapshotChanged{.snapshot = std::make_shared<const Snapshot>(snapshot)};
}

Step events(std::vector<UiEvent> list, milliseconds after = milliseconds(0)) {
    return {.woke = TuiPort::Woke::Events, .events = std::move(list), .after = after};
}

Step firstSnapshot() { return events({shown(mockSnapshot())}); }

Step typed(std::u16string units) { return {.woke = TuiPort::Woke::Input, .input = std::move(units)}; }

std::expected<void, Error> drive(ScriptedPort& port, Fixture& f, const LoopOptions& options = {}) {
    return runLoop(port, f.screen, options);
}

TEST_CASE("Nothing is written before the first snapshot") {
    Fixture f;
    ScriptedPort port({events({ui_event::Noticed{.notice = notice::ConfigReloaded{}}}), typed(u"j"), firstSnapshot()});

    REQUIRE(drive(port, f));

    CHECK(port.waits_before == std::vector<size_t>{3});
}

TEST_CASE("Stop ends the loop") {
    Fixture f;
    ScriptedPort port({Step{.woke = TuiPort::Woke::Stop}, firstSnapshot()});

    REQUIRE(drive(port, f));

    CHECK(port.taken == 1);
}

TEST_CASE("A quit of the core ends the loop") {
    Fixture f;
    ScriptedPort port({events({ui_event::Quit{}}), firstSnapshot()});

    REQUIRE(drive(port, f));

    CHECK(port.taken == 1);
}

TEST_CASE("The key that quits ends the loop, and the keys behind it are not run") {
    Fixture f;
    ScriptedPort port({firstSnapshot(), typed(u"qs"), typed(u"j")});

    REQUIRE(drive(port, f));

    CHECK(port.taken == 2);
    CHECK(f.sent<intent::Toggle>().empty());
}

TEST_CASE("A lone ESC is Escape after a silence that an event does not start again") {
    Fixture f;
    ScriptedPort port({firstSnapshot(), typed(u" j "), typed(u"\x1b"),
                       events({ui_event::Noticed{.notice = notice::ConfigReloaded{}}}, milliseconds(15)),
                       Step{.woke = TuiPort::Woke::TimeOut, .after = milliseconds(5)}, typed(u"s")});

    REQUIRE(drive(port, f));

    const std::vector<std::optional<milliseconds>> limits{std::nullopt,    std::nullopt, std::nullopt, milliseconds(20),
                                                          milliseconds(5), std::nullopt, std::nullopt};
    CHECK(port.limits == limits);
    // The two marks are gone, so that the row under the cursor is started alone.
    const std::vector<intent::Toggle> toggles = f.sent<intent::Toggle>();
    REQUIRE(toggles.size() == 1);
    CHECK(toggles.front().targets.size() == 1);
}

TEST_CASE("An event that changes nothing writes no second frame") {
    Fixture f;
    ScriptedPort port({firstSnapshot(), firstSnapshot()});

    REQUIRE(drive(port, f));

    CHECK(port.frames.size() == 1);
}

TEST_CASE("The events of one wake-up are drawn in one frame") {
    Fixture f;
    Snapshot second = mockSnapshot();
    second.limit += 1;
    Snapshot third = second;
    third.limit += 1;
    ScriptedPort port({firstSnapshot(), events({shown(second), shown(third)})});

    REQUIRE(drive(port, f));

    CHECK(port.frames.size() == 2);
}

TEST_CASE("A new size of the window writes another frame") {
    Fixture f;
    // The console tells a new size by a record without a character.
    ScriptedPort port({firstSnapshot(), Step{.woke = TuiPort::Woke::Input, .size = std::pair(100, 30)}});

    REQUIRE(drive(port, f));

    CHECK(port.frames.size() == 2);
}

TEST_CASE("A read of the console that fails ends the loop with its error") {
    Fixture f;
    ScriptedPort port({firstSnapshot(), Step{.woke = TuiPort::Woke::Input, .failure = Error{"gone"}}, typed(u"j")});

    const std::expected<void, Error> result = drive(port, f);

    REQUIRE_FALSE(result);
    CHECK(result.error().message == "gone");
    CHECK(port.taken == 2);
}

TEST_CASE("With end_after_first_frame the loop ends when the first frame is written") {
    Fixture f;
    ScriptedPort port({firstSnapshot(), typed(u"j")});
    size_t told = 0;

    REQUIRE(drive(port, f, {.first_frame = [&told] { ++told; }, .end_after_first_frame = true}));

    CHECK(port.taken == 1);
    CHECK(port.frames.size() == 1);
    CHECK(told == 1);
}

TEST_CASE("A sequence that means nothing here is given out for the log") {
    Fixture f;
    ScriptedPort port({typed(u"\x1b[99~")});
    std::vector<std::string> dropped;

    REQUIRE(drive(port, f, {.dropped = [&dropped](std::string_view sequence) { dropped.emplace_back(sequence); }}));

    CHECK(dropped == std::vector<std::string>{"ESC[99~"});
}

TEST_CASE("A frame hides the cursor, and shows it at the caret when there is one") {
    const ConsoleRestorer restore_console;
    const ftxui::Screen screen(3, 1);

    CHECK(frameText(screen, std::nullopt) == "\x1b[?2026h\x1b[?25l\x1b[H   \x1b[?2026l");
    CHECK(frameText(screen, Caret{.x = 2, .y = 0}) == "\x1b[?2026h\x1b[?25l\x1b[H   \x1b[1;3H\x1b[?25h\x1b[?2026l");
}

}  // namespace
}  // namespace dwso::tui_test
