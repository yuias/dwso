#ifndef DWSO_TESTS_UI_WINDOW_FIXTURE_H_
#define DWSO_TESTS_UI_WINDOW_FIXTURE_H_

#include <algorithm>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "contract/event.h"
#include "fakes.h"
#include "support/mock_data.h"
#include "ui/main_window.h"

namespace dwso {

class FakeWindowHost : public BasicFakeHost<WindowHost> {
public:
    std::vector<Intent> intents;
    std::expected<UrlInput, ClipboardError> urls = UrlInput{};
    int closes = 0;
    std::vector<Drawing> drawings;                  // what setDrawing was asked for
    std::expected<void, std::string> drawing = {};  // what it and checkDrawing answer
    std::vector<std::optional<TrayContent>> trays;  // what setTray was given
    bool tray_ready = true;                         // what trayReady answers
    int hides = 0;
    int shows = 0;

    void send(Intent intent) override { intents.push_back(std::move(intent)); }
    std::expected<UrlInput, ClipboardError> readUrls() override { return urls; }
    std::expected<void, std::string> checkDrawing(Drawing /*wanted*/) override { return drawing; }
    std::expected<void, std::string> setDrawing(Drawing wanted) override {
        drawings.push_back(wanted);
        return drawing;
    }
    void closeWindow() override { ++closes; }
    void setTray(std::optional<TrayContent> content) override { trays.push_back(std::move(content)); }
    bool trayReady() override { return tray_ready; }
    void hideWindow() override { ++hides; }
    void showWindow() override { ++shows; }

    // The intents of one kind, in the order in which they were sent.
    template <class T>
    std::vector<T> sent() const {
        std::vector<T> found;
        for (const Intent& intent : intents) {
            if (const T* one = std::get_if<T>(&intent)) found.push_back(*one);
        }
        return found;
    }
};

// A main window of the size of the mock that draws into a fake canvas.
struct WindowFixture {
    FakeWindowHost host;
    MainWindow window{host, true, {.version = "1.2.3 (abcdef0)", .pipe = R"(\\.\pipe\dwso-test)"}};
    FakeCanvas canvas;
    Rect area{0, 0, 1120, 700};

    WindowFixture() = default;
    explicit WindowFixture(Snapshot snapshot) { show(std::move(snapshot)); }

    void draw() {
        canvas.calls.clear();
        window.draw(canvas, area);
    }

    void show(Snapshot snapshot) {
        window.onEvent(ui_event::SnapshotChanged{.snapshot = std::make_shared<const Snapshot>(std::move(snapshot))});
        draw();
    }

    const Element* find(std::string_view kind, std::string_view key = {}) const {
        return findElement(window.elements(), {.kind = kind, .key = std::string(key)});
    }

    Rect rectOf(std::string_view kind, std::string_view key = {}) const {
        const Element* const element = find(kind, key);
        REQUIRE(element != nullptr);
        return element->rect;
    }

    static Point centreOf(const Rect& rect) { return {rect.x + rect.width / 2, rect.y + rect.height / 2}; }

    void click(Point at, bool shift = false, bool ctrl = false) {
        window.pointerDown(Button::Left, {.position = at, .shift = shift, .click_count = 1, .ctrl = ctrl});
        window.pointerUp(Button::Left, at);
        draw();
    }

    void click(std::string_view kind, std::string_view key = {}) { click(centreOf(rectOf(kind, key))); }

    void rightClick(Point at) {
        window.pointerDown(Button::Right, {.position = at, .shift = false, .click_count = 1});
        window.pointerUp(Button::Right, at);
        draw();
    }

    void rightClick(std::string_view kind, std::string_view key = {}) { rightClick(centreOf(rectOf(kind, key))); }

    void move(Point at) {
        window.pointerMove(at);
        draw();
    }

    // The names of the lines of a panel from the first, without the separators.
    std::vector<std::string> linesOf(std::string_view kind) const {
        std::vector<std::string> found;
        for (const Element& element : window.elements()) {
            if (element.id.kind == kind) found.push_back(element.name);
        }
        return found;
    }

    void key(const KeyEvent& event) {
        window.keyDown(event);
        draw();
    }

    void key(Key pressed, bool shift = false, bool ctrl = false) {
        key(KeyEvent{.key = pressed, .shift = shift, .ctrl = ctrl, .alt = false});
    }

    // The texts that were drawn from a point inside the area, in the order of the calls.
    std::vector<std::string> textsIn(const Rect& inside) const {
        std::vector<std::string> found;
        for (const DrawCall& call : canvas.calls) {
            if (call.type == DrawCall::Type::Text && contains(inside, {call.rect.x, call.rect.y})) {
                found.push_back(call.text);
            }
        }
        return found;
    }

    bool shows(std::string_view shown) const {
        return std::ranges::any_of(canvas.calls, [shown](const DrawCall& call) {
            return call.type == DrawCall::Type::Text && call.text == shown;
        });
    }

    bool fills(const Rect& rect, const Color& color) const {
        return std::ranges::any_of(canvas.calls, [&](const DrawCall& call) {
            return call.type == DrawCall::Type::Fill && call.rect == rect && call.color == color;
        });
    }
};

}  // namespace dwso

#endif  // DWSO_TESTS_UI_WINDOW_FIXTURE_H_
