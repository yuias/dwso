#ifndef DWSO_SHELL_WINDOWS_WINDOW_H_
#define DWSO_SHELL_WINDOWS_WINDOW_H_

#include <windows.h>

#include <ole2.h>
#include <wil/resource.h>

#include <chrono>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "contract/event.h"
#include "contract/intent.h"
#include "shell/windows/d2d_canvas.h"
#include "shell/windows/dwrite_text.h"
#include "shell/windows/input_method.h"
#include "shell/windows/tray.h"
#include "ui/geometry.h"
#include "ui/screen.h"
#include "ui/text_field.h"

namespace dwso {

using InputContextFactory = std::function<std::unique_ptr<InputContext>(HWND)>;
using KeyState = std::function<bool(int key)>;  // whether the key with this VK_ code is held down

// The SPI_GETWHEELSCROLL setting of Windows: the rows, or for the horizontal wheel the characters, of a notch.
UINT wheelSetting(bool horizontal);

// What a window takes from the program around it and from Windows. Tests replace whatever would read the keyboard, the
// clipboard or a setting of the machine.
struct WindowServices {
    std::function<void(Intent)> send = [](const Intent& /*intent*/) {};
    // What a paste gets.
    std::function<std::expected<UrlInput, ClipboardError>()> read_urls = [] {
        return std::expected<UrlInput, ClipboardError>(PastedData{});
    };
    InputContextFactory input = [](HWND window) { return std::make_unique<ImmInputContext>(window); };
    KeyState key_down = [](int key) { return ::GetKeyState(key) < 0; };
    std::function<bool()> system_dark = [] { return true; };
    std::function<UINT(bool horizontal)> wheel_lines = wheelSetting;
    // What draws with this renderer, and with it its graphics device; throws when that cannot be made.
    std::function<std::unique_ptr<D2DCanvas>(Renderer)> make_canvas = [](Renderer renderer) {
        return std::make_unique<D2DCanvas>(renderer);
    };
    // Makes the window a target of drags from other programs, and ends that.
    std::function<HRESULT(HWND, IDropTarget*)> register_drop = ::RegisterDragDrop;
    std::function<HRESULT(HWND)> revoke_drop = ::RevokeDragDrop;
    // Windows ends the session: what must not be lost is written before this returns, because the process may be ended
    // then. It is called from inside the message, where the screen can be in the middle of a call, so it only reads.
    std::function<void()> session_end = [] {};
    // Whether the window may have an icon in the notification area, and hides and shows itself for it. A window that a
    // test runs does neither.
    bool tray = false;
    NotifyIcon notify_icon = [](DWORD message, NOTIFYICONDATAW& data) {
        return ::Shell_NotifyIconW(message, &data) != FALSE;
    };
};

// Draws a frame. When that finds the graphics device lost, `rebuild` makes what belongs to the device again and the
// frame is drawn once more. Throws when the device is lost the second time too.
void drawFrame(const std::function<FrameResult()>& draw, const std::function<void()>& rebuild);

// What a window is opened with again: the size of its client area, in units of 1/96 inch, as it was while it was
// neither minimised nor maximised, and whether it was maximised.
struct WindowPlacement {
    SIZE size{};
    bool maximised = false;
};

// Who draws the title bar. With Own the screen draws it, at the places of titleZones(), and the window is not smaller
// than the smallest size of the design.
enum class Caption { Windows, Own };

// A window that shows a Screen: it passes it the pointer, the keys and the input method, and draws it. Use it from the
// thread that made it, except post(). An exception while a message is handled or a frame is drawn closes the window and
// is kept in failure(), so that the program can end as it does after a close.
class Window final : public WindowHost {
public:
    // The size of the client area is in units of 1/96 inch. The window is not shown, and has nothing to show until a
    // screen is attached.
    Window(const wchar_t* title, SIZE client_size, Renderer renderer, WindowServices services = {},
           Caption caption = Caption::Windows);
    ~Window() override;
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    HWND hwnd() const { return window_; }  // null after the window was destroyed
    // The screen has to live as long as the messages of the window are handled. It may be destroyed before the window
    // object, which does not use it then.
    void attach(Screen& screen);
    // Gives an event to the handler of setOnEvent, on the thread of the window. May be called from any thread while
    // the object lives; after the window was destroyed the event is dropped.
    void post(UiEvent event);
    void setOnEvent(std::function<void(UiEvent)> handler);
    void setRenderer(Renderer renderer);
    // Gives the window the size that fits its monitor, which initialSize() decides, and keeps it inside the work area.
    // show() maximises it when `maximised`.
    void place(std::optional<SIZE> saved, bool maximised = false);
    // Shows the window for the first time.
    void show();
    // Also after the window was destroyed.
    const WindowPlacement& placement() const { return placement_; }
    // Draws a frame now, also into a window that is not shown. A window that is shown draws when Windows asks for it.
    void drawNow();
    // Lets other programs drop on the window until it is destroyed, which needs OLE on this thread. The error is why it
    // cannot be done.
    std::expected<void, std::string> acceptDrops();
    // Why the window failed; empty while all is well. The window closes itself then.
    const std::string& failure() const { return failure_; }

    TextSystem& textSystem() override { return text_; }
    std::chrono::steady_clock::time_point now() override { return std::chrono::steady_clock::now(); }
    std::optional<std::chrono::milliseconds> caretBlinkInterval() override;
    std::optional<std::string> readClipboard() override;
    bool writeClipboard(std::string_view text) override;
    void requestRedraw() override;
    void finishComposition(CompositionEnd how) override;
    void send(Intent intent) override { services_.send(std::move(intent)); }
    std::expected<UrlInput, ClipboardError> readUrls() override { return services_.read_urls(); }
    std::expected<void, std::string> checkDrawing(Drawing drawing) override;
    // Before the first frame only the way is noted, and the frame makes the device.
    std::expected<void, std::string> setDrawing(Drawing drawing) override;
    // The window is destroyed when the message that is handled now is done with.
    void closeWindow() override;
    // The icon goes with the window.
    void setTray(std::optional<TrayContent> content) override;
    bool trayReady() override { return tray_ != nullptr && tray_->ready(); }
    // Both happen when the message that is handled now is done with, so that the screen is not called meanwhile.
    void hideWindow() override;
    void showWindow() override;

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    LRESULT onMessage(UINT message, WPARAM wparam, LPARAM lparam);
    void fail(const char* why);
    bool onKey(WPARAM key, LPARAM lparam);
    void onCharacter(char16_t unit);
    void onComposition(TextField& field, LPARAM flags);
    void onPointerDown(Button button, LPARAM lparam);
    void onPointerUp(Button button, LPARAM lparam);
    void onWheel(bool horizontal, WPARAM wparam, LPARAM lparam);
    // The messages of a title bar that the screen draws.
    LRESULT onCalcSize(WPARAM wparam, LPARAM lparam);
    LRESULT onHitTest(WPARAM wparam, LPARAM lparam);
    void showCaptionPointer(std::optional<CaptionButton> hovered, std::optional<CaptionButton> pressed);
    // The size of the window around a client area, both in pixels.
    SIZE windowSize(SIZE client, UINT dpi) const;
    void paint();
    // Gives the window the icons for the theme and the scaling of now. They stay as they are when that fails.
    void updateIcons();
    void bringToFront();
    // The error is why the device cannot be made.
    std::expected<std::unique_ptr<D2DCanvas>, std::string> makeCanvas(Renderer renderer) const;
    FrameResult renderTo(UINT width, UINT height);
    void deliverEvents();

    // The field of the screen that has the keyboard; null without one. Asked for each time, because every call into
    // the screen can move the focus.
    TextField* focusedField() const { return screen_ != nullptr ? screen_->focusedField() : nullptr; }
    // After every call into the screen: the input method and the timer follow what it did.
    void afterScreen();
    void pushShellState();
    void syncInput();
    void scheduleFrame(std::optional<std::chrono::milliseconds> wait);
    void placeCandidateWindow();

    Point toUnits(POINT pixel) const;
    // Of a point in the coordinates of the screen.
    Point fromScreen(POINT pixel) const;
    RECT toPixels(const Rect& area) const;

    WindowServices services_;
    DWriteTextSystem text_;
    Renderer renderer_;
    Caption caption_;
    std::optional<bool> dark_border_;  // what Windows was last told
    // For which theme and scaling the icons were made last. The window object outlives its window, so they are
    // destroyed only when nothing shows them.
    std::optional<std::pair<bool, UINT>> icons_for_;
    wil::unique_hicon small_icon_;
    wil::unique_hicon big_icon_;
    HWND window_ = nullptr;
    UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
    std::unique_ptr<InputContext> input_;
    std::unique_ptr<D2DCanvas> canvas_;  // made for the first frame, as chain_
    std::unique_ptr<SwapChain> chain_;
    Screen* screen_ = nullptr;
    bool takes_drops_ = false;  // registered as a drop target
    std::unique_ptr<Tray> tray_;
    ShellState shell_{.active = false};
    WindowPlacement placement_{};
    std::string failure_;

    bool has_focus_ = false;
    bool alt_alone_ = false;             // Alt went down and nothing was pressed since
    std::optional<bool> input_enabled_;  // nothing before the input method was told the first time
    const TextField* input_field_ = nullptr;
    RECT candidate_{};             // where the candidate window was put last
    char16_t high_surrogate_ = 0;  // the first half of a character that arrives in two messages
    unsigned buttons_ = 0;         // of the pointer that are down
    int click_count_ = 0;
    DWORD click_time_ = 0;
    POINT click_position_{};

    std::function<void(UiEvent)> on_event_;
    std::mutex mutex_;  // of what follows, which post() reaches from other threads
    std::deque<UiEvent> events_;
    HWND post_to_ = nullptr;    // the window, as long as it can take events
    bool wake_posted_ = false;  // a message that delivers the events is on its way
};

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_WINDOW_H_
