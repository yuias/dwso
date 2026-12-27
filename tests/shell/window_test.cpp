// Messages are sent to a window that is never shown, and a fake stands for the input method. Nothing here moves the
// focus of the desktop or touches the clipboard.

#include "shell/windows/window.h"

#include <imm.h>
#include <wil/result.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "fake_area.h"
#include "fake_data.h"
#include "icon_picture.h"
#include "support/fields_screen.h"
#include "ui/look_tokens.h"

namespace dwso {
namespace {

constexpr Rect kFirstArea{.x = 12, .y = 12, .width = 300, .height = 28};
constexpr Rect kNarrowArea{.x = 12, .y = 48, .width = 80, .height = 28};
constexpr Rect kDisabledArea{.x = 12, .y = 84, .width = 300, .height = 28};

constexpr LPARAM kCompositionFlags = GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS;

class FakeInputContext final : public InputContext {
public:
    explicit FakeInputContext(HWND window) : window_(window) {}

    std::u16string result_text;
    std::u16string composition_text;
    std::vector<uint8_t> attribute_values;
    std::vector<uint32_t> clause_boundaries;
    int cursor_position = 0;
    std::vector<CompositionEnd> finishes;
    std::vector<RECT> positions;
    bool enabled = true;  // what a window has before anything is said
    std::function<void()> on_finish;

    std::u16string result() override { return result_text; }
    std::u16string composition() override { return composition_text; }
    std::vector<uint8_t> attributes() override { return attribute_values; }
    std::vector<uint32_t> clauses() override { return clause_boundaries; }
    int cursor() override { return cursor_position; }

    void finish(CompositionEnd how) override {
        finishes.push_back(how);
        if (on_finish) on_finish();
        // As ImmNotifyIME does, it sends the messages before it returns.
        const bool complete = how == CompositionEnd::Complete;
        if (complete) result_text = composition_text;
        composition_text.clear();
        ::SendMessageW(window_, WM_IME_COMPOSITION, 0, complete ? GCS_RESULTSTR : 0);
        ::SendMessageW(window_, WM_IME_ENDCOMPOSITION, 0, 0);
    }

    void setPosition(RECT area) override { positions.push_back(area); }
    void setEnabled(bool value) override { enabled = value; }

private:
    HWND window_;
};

// The screen of the fields, which also remembers what reached it.
class RecordingScreen final : public FieldsScreen {
public:
    using FieldsScreen::FieldsScreen;

    std::vector<std::pair<Button, PointerEvent>> presses;
    std::vector<Button> releases;
    std::vector<WheelEvent> wheels;
    std::vector<KeyEvent> keys;
    int close_requests = 0;
    std::function<void()> on_draw;
    std::function<void()> on_key;
    TitleZones zones;
    ShellState shell;
    int font_changes = 0;
    bool menu = false;
    int menu_keys = 0;
    std::string typed_text;  // what no field took
    std::vector<Point> drags;
    std::vector<std::pair<Point, DroppedData>> drops;
    std::vector<TrayCommand> tray_commands;

    void trayCommand(TrayCommand command) override { tray_commands.push_back(command); }

    bool acceptsDrop() const override { return true; }
    void dragOver(Point at) override { drags.push_back(at); }
    void drop(Point at, DroppedData data) override { drops.emplace_back(at, std::move(data)); }

    const TitleZones& titleZones() const override { return zones; }
    bool menuOpen() const override { return menu; }
    void menuKey() override { ++menu_keys; }
    void typed(std::string_view text) override { typed_text += text; }
    void setShellState(const ShellState& state) override {
        shell = state;
        FieldsScreen::setShellState(state);
    }
    void fontsChanged() override { ++font_changes; }

    void draw(Canvas& canvas, Rect window) override {
        if (on_draw) on_draw();
        FieldsScreen::draw(canvas, window);
    }
    void pointerDown(Button button, const PointerEvent& event) override {
        presses.emplace_back(button, event);
        FieldsScreen::pointerDown(button, event);
    }
    void pointerUp(Button button, Point at) override {
        releases.push_back(button);
        FieldsScreen::pointerUp(button, at);
    }
    void wheel(const WheelEvent& event) override { wheels.push_back(event); }
    bool keyDown(const KeyEvent& event) override {
        if (on_key) on_key();
        keys.push_back(event);
        return FieldsScreen::keyDown(event);
    }
    void requestClose() override {
        ++close_requests;
        FieldsScreen::requestClose();
    }
};

struct Fixture {
    FakeInputContext* input = nullptr;
    bool shift = false;
    bool ctrl = false;
    bool alt = false;
    bool system_dark = true;
    std::vector<Renderer> devices;  // what a device was asked for
    bool card_usable = true;
    HRESULT card_error = S_OK;              // what Direct3D answers for the card, when it fails
    wil::com_ptr<IDropTarget> drop_target;  // what would have been registered
    int revokes = 0;
    int session_ends = 0;
    FakeArea tray_area;
    bool has_tray;
    Window window;
    RecordingScreen screen{window};
    TextField& first = screen.add(kFirstArea);
    TextField& narrow = screen.add(kNarrowArea);
    TextField& disabled = screen.add(kDisabledArea);

    // Only a window with `tray` may be asked for an icon. None is asked to hide or show itself.
    explicit Fixture(Caption caption = Caption::Windows, bool tray = false)
        : has_tray(tray), window(L"dwso test", {.cx = 324, .cy = 124}, Renderer::Software, services(), caption) {
        disabled.setEnabled(false);
        window.attach(screen);
    }

    // Nothing of it reads the keyboard or a setting of the machine.
    WindowServices services() {
        WindowServices given;
        given.input = [this](HWND handle) {
            auto context = std::make_unique<FakeInputContext>(handle);
            input = context.get();
            return context;
        };
        given.key_down = [this](int key) {
            return (key == VK_SHIFT && shift) || (key == VK_CONTROL && ctrl) || (key == VK_MENU && alt);
        };
        given.system_dark = [this] { return system_dark; };
        given.wheel_lines = [](bool /*horizontal*/) { return 5U; };
        // No test makes a window a drop target of the desktop.
        given.register_drop = [this](HWND /*window*/, IDropTarget* target) {
            drop_target = target;
            return S_OK;
        };
        given.revoke_drop = [this](HWND /*window*/) {
            ++revokes;
            return S_OK;
        };
        given.session_end = [this] { ++session_ends; };
        // No test puts an icon into the notification area of the desktop.
        given.tray = has_tray;
        given.notify_icon = tray_area.notify();
        // No test uses the graphics card of the machine: software stands in for it.
        given.make_canvas = [this](Renderer renderer) {
            devices.push_back(renderer);
            if (renderer == Renderer::Hardware && FAILED(card_error)) THROW_HR(card_error);
            if (renderer == Renderer::Hardware && !card_usable) throw std::runtime_error("no card");
            return std::make_unique<D2DCanvas>(Renderer::Software);
        };
        return given;
    }

    // Delivers what was posted to this thread.
    static void pump() {
        MSG message{};
        while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) ::DispatchMessageW(&message);
    }

    // The wheel tells where the pointer is in the coordinates of the screen.
    void turn(UINT message, int delta, POINT at) const {
        ::ClientToScreen(window.hwnd(), &at);
        send(message, MAKEWPARAM(0, static_cast<WORD>(delta)), MAKELPARAM(at.x, at.y));
    }

    void send(UINT message, WPARAM wparam = 0, LPARAM lparam = 0) const {
        ::SendMessageW(window.hwnd(), message, wparam, lparam);
    }

    // In pixels, which are the units of length until the scaling is changed.
    void mouse(UINT message, int x, int y) const { send(message, MK_LBUTTON, MAKELPARAM(x, y)); }

    void press(int x, int y) const {
        mouse(WM_LBUTTONDOWN, x, y);
        mouse(WM_LBUTTONUP, x, y);
    }

    void type(std::u16string_view text) const {
        for (const char16_t unit : text) send(WM_CHAR, unit);
    }

    // One clause with the cursor at its end.
    void compose(std::u16string_view text, uint8_t attribute = ATTR_INPUT) const {
        input->composition_text = text;
        input->attribute_values.assign(text.size(), attribute);
        input->clause_boundaries = {0, static_cast<uint32_t>(text.size())};
        input->cursor_position = static_cast<int>(text.size());
        if (!first.composing() && !narrow.composing()) send(WM_IME_STARTCOMPOSITION);
        send(WM_IME_COMPOSITION, 0, kCompositionFlags);
    }

    void commit(std::u16string_view text) const {
        input->result_text = text;
        input->composition_text.clear();
        send(WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
        send(WM_IME_ENDCOMPOSITION);
    }
};

bool isPosition(const RECT& position, const Rect& area, float scale) {
    const auto pixels = [scale](float length) { return std::lround(length * scale); };
    return position.left == pixels(area.x) && position.top == pixels(area.y) &&
           position.right == pixels(area.x + area.width) && position.bottom == pixels(area.y + area.height);
}

TEST_CASE("The input method is off without a focused field") {
    Fixture f;
    CHECK_FALSE(f.input->enabled);
    f.send(WM_SETFOCUS);
    CHECK_FALSE(f.input->enabled);
    f.press(100, 26);
    CHECK(f.input->enabled);
    f.press(100, 118);  // below the fields
    CHECK_FALSE(f.input->enabled);
    f.press(150, 26);
    CHECK(f.input->enabled);
    f.press(100, 98);  // the disabled field
    CHECK_FALSE(f.input->enabled);
    f.send(WM_KEYDOWN, VK_TAB);
    CHECK(f.input->enabled);
    f.send(WM_KILLFOCUS);
    CHECK_FALSE(f.input->enabled);
    f.send(WM_SETFOCUS);
    CHECK(f.input->enabled);
}

TEST_CASE("Losing the focus while composing completes the composition") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(40, 62);  // the narrow field
    f.compose(u"\u306B\u307B\u3093");
    bool composing_at_finish = false;
    f.input->on_finish = [&] { composing_at_finish = f.narrow.composing(); };

    f.send(WM_KILLFOCUS);
    CHECK(f.input->finishes == std::vector{CompositionEnd::Complete});
    // The field discards a composition when it loses the focus, so it still had it.
    CHECK(composing_at_finish);
    CHECK(f.narrow.text() == "\u306B\u307B\u3093");
    CHECK_FALSE(f.narrow.composing());
    CHECK_FALSE(f.input->enabled);

    // The same field has the focus again.
    f.send(WM_SETFOCUS);
    CHECK(f.input->enabled);
    f.type(u"a");
    CHECK(f.narrow.text() == "\u306B\u307B\u3093a");
    CHECK(f.first.text().empty());
}

TEST_CASE("Tab while composing completes the composition before the focus moves") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.compose(u"\u306B\u307B\u3093");
    bool composing_at_finish = false;
    f.input->on_finish = [&] { composing_at_finish = f.first.composing(); };

    f.send(WM_KEYDOWN, VK_TAB);
    CHECK(f.input->finishes == std::vector{CompositionEnd::Complete});
    CHECK(composing_at_finish);
    CHECK(f.first.text() == "\u306B\u307B\u3093");
    CHECK(f.narrow.text().empty());
    f.type(u"a");
    CHECK(f.narrow.text() == "a");
}

TEST_CASE("A press sent to the window while composing completes the composition") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.compose(u"\u306B\u307B\u3093");

    SECTION("in the same field") {
        f.press(200, 26);
        CHECK(f.input->finishes == std::vector{CompositionEnd::Complete});
        CHECK(f.first.text() == "\u306B\u307B\u3093");
        f.type(u"a");
        CHECK(f.first.text() == "\u306B\u307B\u3093a");
    }
    SECTION("in another field") {
        f.press(40, 62);
        CHECK(f.input->finishes == std::vector{CompositionEnd::Complete});
        CHECK(f.first.text() == "\u306B\u307B\u3093");
        f.type(u"a");
        CHECK(f.narrow.text() == "a");
    }
}

TEST_CASE("A character typed after a commit is inserted") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.compose(u"\u65E5\u672C", ATTR_TARGET_CONVERTED);
    f.commit(u"\u65E5\u672C");
    f.type(u"a");
    CHECK(f.first.text() == "\u65E5\u672Ca");
}

TEST_CASE("A character that no field takes reaches the screen") {
    Fixture f;
    f.type(u"ä");
    CHECK(f.screen.typed_text == "ä");
}

TEST_CASE("A surrogate pair arrives as one insertion") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    int changes = 0;
    f.first.setOnChange([&] { ++changes; });
    f.send(WM_CHAR, 0xD83D);
    CHECK(f.first.text().empty());
    f.send(WM_CHAR, 0xDE00);
    CHECK(f.first.text() == "\U0001F600");
    CHECK(changes == 1);
}

TEST_CASE("A result and a composition in one message are dispatched in that order") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.compose(u"\u306B\u307B\u3093\u3054");
    f.input->result_text = u"\u65E5\u672C";
    f.input->composition_text = u"\u3054";
    f.input->attribute_values = {ATTR_INPUT};
    f.input->clause_boundaries = {0, 1};
    f.input->cursor_position = 1;
    f.send(WM_IME_COMPOSITION, 0, GCS_RESULTSTR | kCompositionFlags);
    CHECK(f.first.text() == "\u65E5\u672C");
    CHECK(f.first.composing());
    // The composition is shown behind the committed text. In the other order it would have been emptied by the commit.
    const float composing_x = f.first.caretRect().x;
    f.send(WM_IME_ENDCOMPOSITION);
    CHECK(composing_x > f.first.caretRect().x);
}

TEST_CASE("A composition message without flags drops the composition") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.type(u"ab");
    const float x = f.first.caretRect().x;
    f.compose(u"\u306B");
    CHECK(f.first.caretRect().x > x);
    f.send(WM_IME_COMPOSITION);
    CHECK(f.first.caretRect().x == x);
    f.send(WM_IME_ENDCOMPOSITION);
    CHECK(f.first.text() == "ab");
    CHECK_FALSE(f.first.composing());
}

TEST_CASE("A move to another clause without the composition string is taken") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.compose(u"\u4ECA\u65E5\u306F", ATTR_CONVERTED);
    f.input->clause_boundaries = {0, 2, 3};
    f.input->attribute_values = {ATTR_TARGET_CONVERTED, ATTR_TARGET_CONVERTED, ATTR_CONVERTED};
    f.send(WM_IME_COMPOSITION, 0, GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS);
    const Rect start = f.first.compositionRect();
    f.input->attribute_values = {ATTR_CONVERTED, ATTR_CONVERTED, ATTR_TARGET_CONVERTED};
    f.send(WM_IME_COMPOSITION, 0, GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS);
    CHECK(f.first.compositionRect().x > start.x);
    CHECK(isPosition(f.input->positions.back(), f.first.compositionRect(), 1));
}

TEST_CASE("A key that the input method takes leaves the composition") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.compose(u"\u306B");
    f.send(WM_KEYDOWN, VK_PROCESSKEY);
    CHECK(f.input->finishes.empty());
    CHECK(f.first.composing());
    CHECK(f.first.text().empty());
}

TEST_CASE("The candidate window is placed in pixels of the window") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(40, 62);  // the narrow field

    RECT window_area{};
    ::GetWindowRect(f.window.hwnd(), &window_area);
    const auto area = reinterpret_cast<LPARAM>(&window_area);
    f.send(WM_DPICHANGED, MAKEWPARAM(144, 144), area);

    f.compose(u"\u306B\u307B\u3093", ATTR_TARGET_CONVERTED);
    REQUIRE_FALSE(f.input->positions.empty());
    CHECK(isPosition(f.input->positions.back(), f.narrow.compositionRect(), 1.5F));
    f.commit(u"");

    // More text than the field can show, so that it scrolls.
    f.type(u"abcdefghijklmnopqrstuvwxyz");
    f.compose(u"\u306B\u307B\u3093", ATTR_TARGET_CONVERTED);
    const Rect scrolled = f.narrow.compositionRect();
    CHECK(scrolled.x >= kNarrowArea.x);
    CHECK(scrolled.x + scrolled.width <= kNarrowArea.x + kNarrowArea.width);
    CHECK(isPosition(f.input->positions.back(), scrolled, 1.5F));

    // A change of the size or of the scaling places it again.
    f.input->positions.clear();
    f.send(WM_SIZE, SIZE_RESTORED, MAKELPARAM(486, 186));
    REQUIRE(f.input->positions.size() == 1);
    CHECK(isPosition(f.input->positions.back(), f.narrow.compositionRect(), 1.5F));
    f.send(WM_DPICHANGED, MAKEWPARAM(96, 96), area);
    CHECK(isPosition(f.input->positions.back(), f.narrow.compositionRect(), 1));
}

TEST_CASE("Other programs can ask where the caret is") {
    Fixture f;
    const auto caretInfo = [] {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        REQUIRE(::GetGUIThreadInfo(::GetCurrentThreadId(), &info));
        return info;
    };
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.type(u"abc");
    f.send(WM_PAINT);
    const GUITHREADINFO info = caretInfo();
    CHECK(info.hwndCaret == f.window.hwnd());
    CHECK(info.rcCaret.left == std::lround(f.first.caretRect().x));
    CHECK(info.rcCaret.top == std::lround(f.first.caretRect().y));

    f.send(WM_KILLFOCUS);
    CHECK(caretInfo().hwndCaret == nullptr);
}

TEST_CASE("Tab and Shift+Tab pass over a disabled field") {
    Fixture f;
    f.send(WM_SETFOCUS);
    const auto tabAndType = [&](char16_t unit) {
        f.send(WM_KEYDOWN, VK_TAB);
        f.send(WM_CHAR, u'\t');  // as TranslateMessage adds it
        f.send(WM_CHAR, unit);
    };
    tabAndType(u'a');
    tabAndType(u'b');
    tabAndType(u'c');
    f.shift = true;
    tabAndType(u'd');
    CHECK(f.first.text() == "ac");
    CHECK(f.narrow.text() == "bd");
    CHECK(f.disabled.text().empty());
}

TEST_CASE("Three presses in one place select a word and then everything") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.first.setText("foo bar");
    f.press(22, 26);
    CHECK(f.first.anchor() == f.first.caret());
    f.press(22, 26);
    CHECK(f.first.anchor() == 0);
    CHECK(f.first.caret() == 3);
    f.press(22, 26);
    CHECK(f.first.anchor() == 0);
    CHECK(f.first.caret() == 7);
    f.press(22, 26);  // a new sequence
    CHECK(f.first.anchor() == f.first.caret());
}

TEST_CASE("Dragging selects until the button or the capture is released") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.first.setText("abcdefgh");

    f.mouse(WM_LBUTTONDOWN, 18, 26);
    f.mouse(WM_MOUSEMOVE, 300, 26);
    CHECK(f.first.anchor() == 0);
    CHECK(f.first.caret() == 8);
    // Left of the window, where a captured pointer has negative coordinates.
    f.mouse(WM_MOUSEMOVE, -10, 26);
    CHECK(f.first.caret() == 0);
    f.mouse(WM_LBUTTONUP, -10, 26);
    f.mouse(WM_MOUSEMOVE, 300, 26);
    CHECK(f.first.caret() == 0);

    f.mouse(WM_LBUTTONDOWN, 250, 26);
    f.send(WM_CAPTURECHANGED);
    f.mouse(WM_MOUSEMOVE, 18, 26);
    CHECK(f.first.anchor() == 8);
    CHECK(f.first.caret() == 8);
    f.mouse(WM_LBUTTONUP, 18, 26);
}

TEST_CASE("Frames can be drawn before and after a change of size") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.send(WM_PAINT);
    REQUIRE(::SetWindowPos(f.window.hwnd(), nullptr, 0, 0, 500, 300, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    f.send(WM_PAINT);
    REQUIRE(::SetWindowPos(f.window.hwnd(), nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    f.send(WM_PAINT);
    Fixture::pump();
    CHECK(f.window.failure().empty());
    CHECK(f.window.hwnd() != nullptr);
}

// Whether the timer of the blinking caret, kCaretTimer of window.cpp, was running. It is stopped.
bool stopCaretTimer(HWND window) { return ::KillTimer(window, 1) != FALSE; }

TEST_CASE("The caret timer runs only while the caret blinks") {
    const UINT blink = ::GetCaretBlinkTime();
    if (blink == 0 || blink == INFINITE) SKIP("The caret of this system does not blink");
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.send(WM_PAINT);
    CHECK(stopCaretTimer(f.window.hwnd()));

    f.send(WM_PAINT);
    f.send(WM_KILLFOCUS);
    f.send(WM_PAINT);
    CHECK_FALSE(stopCaretTimer(f.window.hwnd()));

    f.send(WM_SETFOCUS);
    f.send(WM_PAINT);
    CHECK(stopCaretTimer(f.window.hwnd()));

    // The caret stays visible while composing.
    f.send(WM_PAINT);
    f.compose(u"\u306B");
    f.send(WM_PAINT);
    CHECK_FALSE(stopCaretTimer(f.window.hwnd()));
}

TEST_CASE("A notch of the wheel reaches the screen with what it moves") {
    Fixture f;
    f.turn(WM_MOUSEWHEEL, WHEEL_DELTA, {.x = 100, .y = 26});
    REQUIRE(f.screen.wheels.size() == 1);
    const WheelEvent& event = f.screen.wheels.front();
    CHECK(event.position.x == 100);
    CHECK(event.position.y == 26);
    CHECK(event.x == 0);
    CHECK(event.y == 1);
    CHECK(event.rows == 5);
}

TEST_CASE("With Shift the wheel goes sideways") {
    Fixture f;
    f.shift = true;
    f.turn(WM_MOUSEWHEEL, -WHEEL_DELTA, {.x = 100, .y = 26});
    REQUIRE(f.screen.wheels.size() == 1);
    CHECK(f.screen.wheels.front().x == 1);
    CHECK(f.screen.wheels.front().y == 0);
}

TEST_CASE("The right button reaches the screen") {
    Fixture f;
    f.mouse(WM_RBUTTONDOWN, 100, 26);
    f.mouse(WM_RBUTTONUP, 100, 26);
    REQUIRE(f.screen.presses.size() == 1);
    CHECK(f.screen.presses.front().first == Button::Right);
    CHECK(f.screen.releases == std::vector{Button::Right});
}

TEST_CASE("A press says whether Ctrl is held") {
    Fixture f;
    f.ctrl = true;
    f.press(100, 26);
    REQUIRE(f.screen.presses.size() == 1);
    CHECK(f.screen.presses.front().second.ctrl);
}

TEST_CASE("A key that is held down arrives as a repeat") {
    Fixture f;
    f.send(WM_KEYDOWN, VK_DOWN);
    f.send(WM_KEYDOWN, VK_DOWN, MAKELPARAM(1, KF_REPEAT));
    REQUIRE(f.screen.keys.size() == 2);
    CHECK_FALSE(f.screen.keys[0].repeat);
    CHECK(f.screen.keys[1].repeat);
}

TEST_CASE("A key with Alt reaches the screen") {
    Fixture f;
    f.alt = true;
    f.send(WM_SYSKEYDOWN, VK_UP);
    REQUIRE(f.screen.keys.size() == 1);
    CHECK(f.screen.keys.front().key == Key::Up);
    CHECK(f.screen.keys.front().alt);
}

TEST_CASE("An event of another thread reaches the handler on the thread of the window") {
    Fixture f;
    std::vector<std::thread::id> handled;
    f.window.setOnEvent([&](const UiEvent& event) {
        if (std::holds_alternative<ui_event::Quit>(event)) handled.push_back(std::this_thread::get_id());
    });
    std::thread([&] { f.window.post(ui_event::Quit{}); }).join();
    CHECK(handled.empty());
    Fixture::pump();
    CHECK(handled == std::vector{std::this_thread::get_id()});
}

TEST_CASE("An event that is posted after the window is gone is dropped") {
    Fixture f;
    int handled = 0;
    f.window.setOnEvent([&](const UiEvent& /*event*/) { ++handled; });
    ::DestroyWindow(f.window.hwnd());
    f.window.post(ui_event::Quit{});
    Fixture::pump();
    CHECK(handled == 0);
}

TEST_CASE("The screen is asked to close, and the window goes once it agrees") {
    Fixture f;
    f.send(WM_CLOSE);
    CHECK(f.screen.close_requests == 1);
    Fixture::pump();
    CHECK(f.window.hwnd() == nullptr);
}

TEST_CASE("The question whether the session may end is answered with yes, without asking the screen") {
    const Fixture f;
    CHECK(::SendMessageW(f.window.hwnd(), WM_QUERYENDSESSION, 0, ENDSESSION_LOGOFF) == TRUE);
    CHECK(f.screen.close_requests == 0);
}

TEST_CASE("The end of the session is told once, before the message returns, and closes the window") {
    Fixture f;
    f.send(WM_ENDSESSION, TRUE, ENDSESSION_LOGOFF);
    CHECK(f.session_ends == 1);
    Fixture::pump();
    CHECK(f.window.hwnd() == nullptr);
}

TEST_CASE("A log-off that is cancelled leaves the window") {
    Fixture f;
    f.send(WM_ENDSESSION, FALSE, ENDSESSION_LOGOFF);
    Fixture::pump();
    CHECK(f.session_ends == 0);
    CHECK(f.window.hwnd() != nullptr);
}

TEST_CASE("An exception while a message is handled closes the window and is kept") {
    Fixture f;
    f.screen.on_key = [] { throw std::runtime_error("broken"); };
    f.send(WM_KEYDOWN, VK_LEFT);
    CHECK(f.window.failure() == "broken");
    Fixture::pump();
    CHECK(f.window.hwnd() == nullptr);
}

TEST_CASE("The candidate window follows a field that a frame moves") {
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.compose(u"\u306B");
    constexpr Rect kMoved{.x = 12, .y = 90, .width = 300, .height = 28};
    f.screen.on_draw = [&] { f.first.setBounds(kMoved); };
    f.send(WM_PAINT);
    CHECK(isPosition(f.input->positions.back(), f.first.compositionRect(), 1));
    CHECK(f.input->positions.back().top > std::lround(kMoved.y));
}

TEST_CASE("Frames are drawn after the renderer was made again") {
    Fixture f;
    f.send(WM_PAINT);
    f.window.setRenderer(Renderer::Software);
    f.send(WM_PAINT);
    CHECK(f.window.failure().empty());
}

// What the window says a point of its client area is.
LRESULT hitAt(const Fixture& f, POINT point) {
    ::ClientToScreen(f.window.hwnd(), &point);
    return ::SendMessageW(f.window.hwnd(), WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
}

TEST_CASE("With an own title bar the client area begins at the top of the window") {
    const Fixture f(Caption::Own);
    RECT window{};
    ::GetWindowRect(f.window.hwnd(), &window);
    POINT client{};
    ::ClientToScreen(f.window.hwnd(), &client);
    CHECK(client.y == window.top);
    CHECK(client.x > window.left);
}

TEST_CASE("A window with its own title bar is not made smaller than 720 by 512") {
    const Fixture f(Caption::Own);
    ::SetWindowPos(f.window.hwnd(), nullptr, 0, 0, 100, 100, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    RECT client{};
    ::GetClientRect(f.window.hwnd(), &client);
    CHECK(client.right == 720);
    CHECK(client.bottom == 512);
}

TEST_CASE("The maximise button of the title bar is one to Windows") {
    Fixture f(Caption::Own);
    f.screen.zones = {.bar = {.x = 0, .y = 0, .width = 720, .height = 40},
                      .buttons = {Rect{582, 0, 46, 40}, Rect{628, 0, 46, 40}, Rect{674, 0, 46, 40}}};
    CHECK(hitAt(f, {.x = 650, .y = 20}) == HTMAXBUTTON);
    CHECK(hitAt(f, {.x = 300, .y = 20}) == HTCAPTION);
}

TEST_CASE("With a menu open the empty part of the title bar is the screen's") {
    Fixture f(Caption::Own);
    f.screen.zones = {.bar = {.x = 0, .y = 0, .width = 720, .height = 40}};
    f.screen.menu = true;
    CHECK(hitAt(f, {.x = 300, .y = 20}) == HTCLIENT);
}

// Windows sends SC_KEYMENU when a tap of Alt is complete. Sent here, as a window without the focus gets none.
TEST_CASE("A tap of Alt reaches the screen") {
    Fixture f;
    f.send(WM_SYSKEYDOWN, VK_MENU);
    f.send(WM_SYSCOMMAND, SC_KEYMENU);
    CHECK(f.screen.menu_keys == 1);
}

TEST_CASE("Alt that was held for another key is no tap") {
    Fixture f;
    f.send(WM_SYSKEYDOWN, VK_MENU);
    f.send(WM_SYSKEYDOWN, VK_UP);
    f.send(WM_SYSCOMMAND, SC_KEYMENU);
    CHECK(f.screen.menu_keys == 0);
}

TEST_CASE("The character of a key that the screen took does not reach a field") {
    Fixture f;
    f.send(WM_SETFOCUS);
    // As TranslateMessage leaves it in the queue before the key is handled.
    ::PostMessageW(f.window.hwnd(), WM_CHAR, u'x', 0);
    f.send(WM_KEYDOWN, VK_TAB);  // moves the focus to the first field
    Fixture::pump();
    CHECK(f.first.text().empty());
}

TEST_CASE("The pointer on a caption button reaches the screen") {
    Fixture f(Caption::Own);
    f.send(WM_NCMOUSEMOVE, HTMAXBUTTON);
    CHECK(f.screen.shell.hovered == CaptionButton::Maximise);
    f.send(WM_NCMOUSELEAVE);
    CHECK_FALSE(f.screen.shell.hovered.has_value());
}

TEST_CASE("A caption button acts when it is released on the one that was pressed") {
    Fixture f(Caption::Own);
    f.send(WM_NCLBUTTONDOWN, HTCLOSE);
    CHECK(f.screen.shell.pressed == CaptionButton::Close);
    f.send(WM_NCLBUTTONUP, HTCLOSE);
    Fixture::pump();
    CHECK(f.screen.close_requests == 1);
}

TEST_CASE("A release on another caption button does nothing") {
    Fixture f(Caption::Own);
    f.send(WM_NCLBUTTONDOWN, HTMINBUTTON);
    f.send(WM_NCLBUTTONUP, HTCLOSE);
    Fixture::pump();
    CHECK(f.screen.close_requests == 0);
    CHECK_FALSE(f.screen.shell.pressed.has_value());
}

TEST_CASE("A change of the theme of Windows reaches the screen") {
    Fixture f;
    f.system_dark = false;
    f.send(WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
    CHECK_FALSE(f.screen.isDark());
}

TEST_CASE("A change of the message font reaches the screen") {
    Fixture f;
    f.send(WM_SETTINGCHANGE, SPI_SETNONCLIENTMETRICS);
    CHECK(f.screen.font_changes == 1);
}

TEST_CASE("The size that a window is opened with again stays while it is minimised") {
    Fixture f;
    f.send(WM_SIZE, SIZE_RESTORED, MAKELPARAM(800, 600));
    f.send(WM_SIZE, SIZE_MINIMIZED, 0);
    CHECK(f.window.placement().size.cx == 800);
    CHECK(f.window.placement().size.cy == 600);
}

TEST_CASE("A maximised window keeps the size that it had before, also when it is minimised then") {
    Fixture f;
    f.send(WM_SIZE, SIZE_RESTORED, MAKELPARAM(800, 600));
    f.send(WM_SIZE, SIZE_MAXIMIZED, MAKELPARAM(1920, 1040));
    f.send(WM_SIZE, SIZE_MINIMIZED, 0);
    CHECK(f.window.placement().maximised);
    CHECK(f.window.placement().size.cx == 800);
}

TEST_CASE("A window without the service of the icon asks the notification area for none") {
    Fixture f;
    f.window.setTray(TrayContent{.tip = "dwso"});
    CHECK_FALSE(f.tray_area.has);
    CHECK_FALSE(f.window.trayReady());
}

TEST_CASE("What the icon asks reaches the screen") {
    Fixture f(Caption::Windows, true);
    f.tray_area.takes = false;
    f.window.setTray(TrayContent{.tip = "dwso"});
    Fixture::pump();
    CHECK(f.screen.tray_commands == std::vector{TrayCommand::IconGone});
}

TEST_CASE("The icon is removed with the window") {
    Fixture f(Caption::Windows, true);
    f.window.setTray(TrayContent{.tip = "dwso"});
    REQUIRE(f.tray_area.has);

    f.window.closeWindow();
    Fixture::pump();

    CHECK_FALSE(f.tray_area.has);
}

// The window is drawn after its scaling became this one.
void drawAt(Fixture& f, WORD dpi) {
    RECT area{};
    ::GetWindowRect(f.window.hwnd(), &area);
    f.send(WM_DPICHANGED, MAKEWPARAM(dpi, dpi), reinterpret_cast<LPARAM>(&area));
    f.window.drawNow();
}

IconPicture iconOfWindow(const Fixture& f, WPARAM which) {
    return pictureOf(reinterpret_cast<HICON>(::SendMessageW(f.window.hwnd(), WM_GETICON, which, 0)));
}

TEST_CASE("The small icon of a window at 144 DPI has 24 pixels and the accent colour") {
    Fixture f;

    drawAt(f, 144);

    const IconPicture icon = iconOfWindow(f, ICON_SMALL);
    CHECK(icon.width == 24);
    CHECK(icon.centre == opaque(tokens::kDark.accent));
}

TEST_CASE("The icons of a window are made again for another theme and scaling") {
    Fixture f;
    drawAt(f, 144);

    f.system_dark = false;
    f.send(WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"ImmersiveColorSet"));
    drawAt(f, 96);

    const IconPicture icon = iconOfWindow(f, ICON_BIG);
    CHECK(icon.width == 32);
    CHECK(icon.centre == opaque(tokens::kLight.accent));
}

TEST_CASE("The icon of the notification area is drawn with the first frame") {
    Fixture f(Caption::Windows, true);
    f.window.setTray(TrayContent{.tip = "dwso"});
    const HICON of_windows = f.tray_area.icon;

    f.window.drawNow();

    CHECK(f.tray_area.icon != of_windows);
}

TEST_CASE("A way of drawing that is set before the first frame makes no device until that frame") {
    Fixture f;
    REQUIRE(f.window.setDrawing(Drawing::Gpu));
    CHECK(f.devices.empty());
    f.window.drawNow();
    CHECK(f.devices == std::vector{Renderer::Hardware});
}

TEST_CASE("Another way of drawing is set up at once after the first frame") {
    Fixture f;
    f.window.drawNow();
    REQUIRE(f.window.setDrawing(Drawing::Gpu));
    f.window.drawNow();
    CHECK(f.devices == std::vector{Renderer::Software, Renderer::Hardware});
    CHECK(f.window.failure().empty());
}

TEST_CASE("A way of drawing that cannot be set up leaves what is in use") {
    Fixture f;
    f.window.drawNow();
    f.card_usable = false;
    const auto set = f.window.setDrawing(Drawing::Gpu);
    REQUIRE_FALSE(set);
    CHECK(set.error() == "no card");
    f.window.drawNow();
    CHECK(f.devices == std::vector{Renderer::Software, Renderer::Hardware});  // nothing was made anew
    CHECK(f.window.failure().empty());
}

TEST_CASE("A check of a graphics card that cannot be used says why and changes nothing") {
    Fixture f;
    f.card_usable = false;
    const auto checked = f.window.checkDrawing(Drawing::Gpu);
    REQUIRE_FALSE(checked);
    CHECK(checked.error() == "no card");
    f.window.drawNow();
    CHECK(f.devices == std::vector{Renderer::Hardware, Renderer::Software});
}

TEST_CASE("The reason of a device that Windows refuses is its message and code, without source files") {
    Fixture f;
    f.card_error = DXGI_ERROR_UNSUPPORTED;
    const auto checked = f.window.checkDrawing(Drawing::Gpu);
    REQUIRE_FALSE(checked);
    // The message is in the language of Windows.
    CHECK(checked.error().contains("0x887A0004"));
    CHECK_FALSE(checked.error().contains(".cpp"));
}

TEST_CASE("A graphics card that cannot be used for the first frame fails the window with what switches back") {
    Fixture f;
    f.card_usable = false;
    REQUIRE(f.window.setDrawing(Drawing::Gpu));
    f.window.drawNow();
    CHECK(f.window.failure() ==
          "the graphics card cannot be used: no card. \"dwso config set gui.drawing software\" switches to software "
          "drawing");
}

TEST_CASE("A lost device is made anew with the same way of drawing") {
    Fixture f;
    REQUIRE(f.window.setDrawing(Drawing::Gpu));
    bool lost = false;
    f.screen.on_draw = [&lost] {
        if (!std::exchange(lost, true)) THROW_HR(DXGI_ERROR_DEVICE_REMOVED);
    };
    f.window.drawNow();
    CHECK(f.devices == std::vector{Renderer::Hardware, Renderer::Hardware});
    CHECK(f.window.failure().empty());
}

TEST_CASE("A lost device is made again and the frame drawn once more") {
    std::vector<std::string> done;
    drawFrame(
            [&] {
                done.emplace_back("draw");
                return done.size() == 1 ? FrameResult::DeviceLost : FrameResult::Shown;
            },
            [&] { done.emplace_back("rebuild"); });
    CHECK(done == std::vector<std::string>{"draw", "rebuild", "draw"});
}

TEST_CASE("A device that is lost twice in a row ends the drawing with an error") {
    int rebuilds = 0;
    CHECK_THROWS_AS(drawFrame([] { return FrameResult::DeviceLost; }, [&] { ++rebuilds; }), std::runtime_error);
    CHECK(rebuilds == 1);
}

TEST_CASE("A window that takes drops gives the screen the drag in its units, and ends that when it is destroyed") {
    Fixture f;
    REQUIRE(f.window.acceptDrops());
    REQUIRE(f.drop_target);
    POINT at{.x = 60, .y = 90};
    ::ClientToScreen(f.window.hwnd(), &at);
    testing::FakeData data({{.format = CF_UNICODETEXT, .bytes = testing::utf16Bytes(u"https://example.com/a")}});
    const float scale = static_cast<float>(::GetDpiForWindow(f.window.hwnd())) / USER_DEFAULT_SCREEN_DPI;

    DWORD effect = DROPEFFECT_COPY;
    REQUIRE(f.drop_target->DragEnter(&data, 0, {at.x, at.y}, &effect) == S_OK);
    REQUIRE(f.drop_target->Drop(&data, 0, {at.x, at.y}, &effect) == S_OK);
    f.window.closeWindow();
    Fixture::pump();

    REQUIRE(f.screen.drags.size() == 1);
    CHECK(f.screen.drags.front().x == 60 / scale);
    CHECK(f.screen.drags.front().y == 90 / scale);
    REQUIRE(f.screen.drops.size() == 1);
    CHECK(f.screen.drops.front().second.text == "https://example.com/a");
    CHECK(f.revokes == 1);
}

}  // namespace
}  // namespace dwso
