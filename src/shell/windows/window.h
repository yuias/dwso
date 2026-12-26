#ifndef DWSO_SHELL_WINDOWS_WINDOW_H_
#define DWSO_SHELL_WINDOWS_WINDOW_H_

#include <windows.h>

#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "shell/windows/d2d_canvas.h"
#include "shell/windows/dwrite_text.h"
#include "shell/windows/input_method.h"
#include "ui/field_host.h"
#include "ui/geometry.h"
#include "ui/text_field.h"

namespace dwso {

// A window that holds text fields: it passes them keys, the pointer and the input method, and draws them. Use it from
// the thread that made it. An exception while a message is handled ends the program.
class Window final : public FieldHost {
public:
    using InputContextFactory = std::function<std::unique_ptr<InputContext>(HWND)>;
    using KeyState = std::function<bool(int key)>;  // whether the key with this VK_ code is held down

    // The size of the client area is in units of 1/96 inch. The window is not shown. input makes the input method of
    // the new window. Tests replace key_down, because the state of the real keyboard reaches every window.
    Window(
            const wchar_t* title, float width, float height, Renderer renderer, const InputContextFactory& input,
            KeyState key_down = [](int key) { return ::GetKeyState(key) < 0; });
    ~Window() override;
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    HWND hwnd() const { return window_; }  // null after the window was destroyed
    // Tab moves through the fields in the order in which they were added.
    TextField& addField();

    TextSystem& textSystem() override { return text_; }
    std::chrono::steady_clock::time_point now() override { return std::chrono::steady_clock::now(); }
    std::optional<std::chrono::milliseconds> caretBlinkInterval() override;
    std::optional<std::string> readClipboard() override;
    bool writeClipboard(std::string_view text) override;
    void requestRedraw() override;
    void finishComposition(CompositionEnd how) override { input_->finish(how); }

private:
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;
    LRESULT onMessage(UINT message, WPARAM wparam, LPARAM lparam);
    void onCharacter(char16_t unit);
    void onComposition(LPARAM flags);
    void onPointerDown(LPARAM lparam);
    void paint();

    // The enabled field at the point, or null.
    TextField* fieldAt(POINT pixel);
    Point toUnits(POINT pixel) const;
    RECT toPixels(const Rect& area) const;
    // Null takes the focus away from the fields.
    void moveFocus(TextField* field);
    void moveFocusByTab(bool backward);
    // Takes the focus from the field that has it, without forgetting which one that is.
    void blurField();
    void updateInputEnabled();
    void placeCandidateWindow();

    DWriteTextSystem text_;
    Renderer renderer_;
    KeyState key_down_;
    HWND window_ = nullptr;
    UINT dpi_ = USER_DEFAULT_SCREEN_DPI;
    std::unique_ptr<InputContext> input_;
    std::unique_ptr<D2DCanvas> canvas_;  // made for the first frame, as chain_
    std::unique_ptr<SwapChain> chain_;
    std::deque<TextField> fields_;  // a deque, because the fields stay where they are when one is added
    TextField* focus_ = nullptr;    // kept while the window does not have the focus
    bool has_focus_ = false;
    char16_t high_surrogate_ = 0;  // the first half of a character that arrives in two messages
    int click_count_ = 0;
    DWORD click_time_ = 0;
    POINT click_position_{};
};

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_WINDOW_H_
