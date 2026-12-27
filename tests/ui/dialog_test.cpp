// What every dialog has, shown with one that only records what it is told.

#include "ui/dialog.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ui/parts.h"
#include "window_fixture.h"

namespace dwso {
namespace {

// A check box and a field in the body, then Cancel and OK.
class ProbeDialog final : public Dialog {
public:
    explicit ProbeDialog(FieldHost& host) : input(host) {}

    TextField input;
    std::vector<std::string> clicks;
    std::vector<size_t> presses;
    std::optional<Size> fixed;
    std::optional<ElementId> wanted;
    Rect body{};
    bool scrolls = false;  // the body is a scroll area of one line with a check box far below it
    float extra = 0;       // the height of a last block without content
    ScrollState scroll;

    DialogView view(Frame& frame, float width) override {
        if (scrolls) {
            return {.title = "Probe",
                    .body = {{.height = 40, .draw = [this](Frame& in, const Rect& rect) {
                                  body = rect;
                                  in.addScroll({.id = {.kind = "probe-scroll"},
                                                .view = rect,
                                                .content_width = rect.width,
                                                .content_height = 200,
                                                .state = &scroll,
                                                .row = 40});
                                  in.pushClip(rect);
                                  parts::checkBox(
                                          in, {.kind = "probe-below"},
                                          {.x = rect.x, .y = rect.y + 120 - scroll.y, .width = 20, .height = 20}, false,
                                          "Below");
                                  in.popClip();
                              }}}};
        }
        std::vector<Block> blocks{{.height = 32, .draw = [this](Frame& in, const Rect& rect) {
                                       body = rect;
                                       parts::checkBox(in, {.kind = "probe-check"},
                                                       {.x = rect.x, .y = rect.y, .width = 20, .height = 20}, false,
                                                       "Check");
                                   }}};
        if (!fixed) {
            for (Block& block : fieldBlocks(frame, width, {.id = {.kind = "probe-field"}, .field = &input})) {
                blocks.push_back(std::move(block));
            }
        }
        if (extra > 0) blocks.push_back({.height = extra, .draw = [](Frame& /*in*/, const Rect& /*rect*/) {}});
        return {.title = "Probe",
                .body = std::move(blocks),
                .buttons = {{.label = "Cancel"}, {.label = "OK", .primary = true}},
                .default_button = 1,
                .fixed = fixed};
    }
    After press(size_t button, DialogContext& /*context*/) override {
        presses.push_back(button);
        return After::Stay;
    }
    void click(const ElementId& id, DialogContext& /*context*/) override { clicks.emplace_back(id.kind); }
    std::optional<ElementId> takeFocus() override { return std::exchange(wanted, std::nullopt); }
};

struct ProbeFixture : WindowFixture {
    ProbeDialog* probe = nullptr;

    ProbeFixture() : WindowFixture(mockSnapshot()) {
        auto owned = std::make_unique<ProbeDialog>(host);
        probe = owned.get();
        window.pushDialog(std::move(owned));
        draw();
    }
};

TEST_CASE("Tab goes from the last button of a dialog to its first control") {
    ProbeFixture f;
    // The check box, the field and the two buttons, and then the check box again.
    for (int i = 0; i < 5; ++i) f.key(Key::Tab);
    f.key(Key::Space);
    CHECK(f.probe->clicks == std::vector<std::string>{"probe-check"});
    CHECK(f.probe->presses.empty());
}

TEST_CASE("Tab to a control outside its scroll area brings it into view") {
    ProbeFixture f;
    f.probe->scrolls = true;
    f.draw();
    f.key(Key::Tab);
    CHECK(f.probe->scroll.y == 100);
    CHECK(f.rectOf("probe-below").height == 20);
}

TEST_CASE("The field of a dialog has the focus again after the window was inactive") {
    ProbeFixture f;
    f.probe->wanted = ElementId{.kind = "probe-field"};
    f.draw();
    REQUIRE(f.window.focusedField() == &f.probe->input);
    f.window.setShellState({.active = false});
    REQUIRE(f.window.focusedField() == nullptr);
    f.window.setShellState({.active = true});
    CHECK(f.window.focusedField() == &f.probe->input);
}

TEST_CASE("Closing a dialog takes the focus from its field and leaves no element of it") {
    ProbeFixture f;
    f.click("probe-field");
    REQUIRE(f.window.focusedField() != nullptr);
    // Before the next frame, because the elements point into the dialog.
    f.window.keyDown({.key = Key::Escape, .shift = false, .ctrl = false, .alt = false});
    CHECK(f.window.focusedField() == nullptr);
    CHECK(f.find("probe-field") == nullptr);
    CHECK(f.find("button", "0") == nullptr);
    CHECK(f.find("beside") == nullptr);
}

TEST_CASE("Under a dialog no tooltip is shown and nothing scrolls") {
    Snapshot long_list = mockSnapshot();
    for (uint8_t i = 1; i <= 30; ++i) {
        Row row = long_list.folders[2].rows.front();
        row.id.bytes[0] = i;
        long_list.folders[2].rows.push_back(row);
    }
    const std::string first = long_list.folders[2].rows.front().id.text();
    ProbeFixture f;
    f.show(long_list);
    const Rect row = f.rectOf("row", first);
    f.window.wheel({.position = {row.x + 5, row.y + 5}, .x = 0, .y = -1, .ctrl = false});
    f.window.pointerMove(WindowFixture::centreOf(f.rectOf("folder", "k1")));
    f.host.time += std::chrono::milliseconds(500);
    f.draw();
    CHECK(f.rectOf("row", first) == row);
    CHECK_FALSE(f.shows(long_list.folders[0].save_path));
}

TEST_CASE("With a dialog open the menu bar belongs to the title bar again") {
    const ProbeFixture f;
    CHECK(f.window.titleZones().items.empty());
}

TEST_CASE("A dialog of a set size gives its body the room between the header and the footer") {
    ProbeFixture f;
    f.probe->fixed = Size{.width = 800, .height = 652};
    f.draw();
    CHECK(f.probe->body.width == 750);
    CHECK(f.probe->body.height == 522);
}

TEST_CASE("A dialog that is higher than the room scrolls its body between title and buttons") {
    ProbeFixture f;
    f.area.height = 320;
    f.probe->extra = 400;
    f.draw();
    const Rect close = f.rectOf("dialog-close");
    const Rect ok = f.rectOf("button", "1");
    CHECK(close.y >= 40);
    CHECK(ok.y + ok.height <= 320);
    const float before = f.probe->body.y;
    f.window.wheel({.position = WindowFixture::centreOf(f.probe->body), .x = 0, .y = -1, .ctrl = false});
    f.draw();
    CHECK(f.probe->body.y < before);
    CHECK(f.rectOf("dialog-close") == close);
    CHECK(f.rectOf("button", "1") == ok);
}

}  // namespace
}  // namespace dwso
