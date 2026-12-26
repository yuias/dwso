// Messages are sent to a window that is never shown, and a fake stands for the input method. Nothing here moves the
// focus of the desktop or touches the clipboard.

#include "shell/windows/window.h"

#include <imm.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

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

// Holds Shift down for the messages of this thread only.
class HeldShift {
public:
    HeldShift() { set(0x80); }
    ~HeldShift() { set(0); }
    HeldShift(const HeldShift&) = delete;
    HeldShift& operator=(const HeldShift&) = delete;

private:
    static void set(BYTE state) {
        BYTE keys[256]{};
        ::GetKeyboardState(keys);
        keys[VK_SHIFT] = state;
        ::SetKeyboardState(keys);
    }
};

struct Fixture {
    FakeInputContext* input = nullptr;
    Window window{L"dwso test", 324, 124, Renderer::Software, [this](HWND handle) {
                      auto context = std::make_unique<FakeInputContext>(handle);
                      input = context.get();
                      return context;
                  }};
    TextField& first = add(kFirstArea);
    TextField& narrow = add(kNarrowArea);
    TextField& disabled = add(kDisabledArea);

    Fixture() {
        disabled.setEnabled(false);
        // Keys that are held on the keyboard while the tests run must not count.
        BYTE keys[256]{};
        ::SetKeyboardState(keys);
    }

    TextField& add(const Rect& area) {
        TextField& field = window.addField();
        field.setBounds(area);
        return field;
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
    {
        const HeldShift shift;
        tabAndType(u'd');
    }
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
    // A failure inside the window procedure would end the test program.
    f.send(WM_PAINT);
    REQUIRE(::SetWindowPos(f.window.hwnd(), nullptr, 0, 0, 500, 300, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    f.send(WM_PAINT);
    REQUIRE(::SetWindowPos(f.window.hwnd(), nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    f.send(WM_PAINT);
    CHECK(f.window.hwnd() != nullptr);
}

// Waits for a timer of the window to fire.
bool timerFires(HWND window, DWORD milliseconds) {
    const DWORD start = ::GetTickCount();
    MSG message{};
    while (::PeekMessageW(&message, window, WM_TIMER, WM_TIMER, PM_REMOVE) == FALSE) {
        const DWORD passed = ::GetTickCount() - start;
        if (passed >= milliseconds) return false;
        ::MsgWaitForMultipleObjects(0, nullptr, FALSE, milliseconds - passed, QS_TIMER);
    }
    return true;
}

TEST_CASE("The caret timer runs only while the caret blinks") {
    const UINT blink = ::GetCaretBlinkTime();
    if (blink == 0 || blink == INFINITE) SKIP("The caret of this system does not blink");
    Fixture f;
    f.send(WM_SETFOCUS);
    f.press(100, 26);
    f.send(WM_PAINT);
    CHECK(timerFires(f.window.hwnd(), 2 * blink + 1000));

    // The caret stays visible while composing.
    f.compose(u"\u306B");
    f.send(WM_PAINT);
    CHECK_FALSE(timerFires(f.window.hwnd(), blink + 200));

    f.send(WM_KILLFOCUS);
    f.send(WM_PAINT);
    CHECK_FALSE(timerFires(f.window.hwnd(), blink + 200));
}

}  // namespace
}  // namespace dwso
