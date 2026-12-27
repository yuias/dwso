#include "shell/windows/window.h"

#include <imm.h>
#include <windowsx.h>
#include <wil/resource.h>
#include <wil/result.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <format>
#include <stdexcept>
#include <utility>

#include "base/utf.h"
#include "shell/windows/drop_target.h"
#include "shell/windows/icon.h"
#include "shell/windows/system_look.h"
#include "shell/windows/title_bar.h"
#include "ui/look_tokens.h"

namespace dwso {
namespace {

constexpr wchar_t kClassName[] = L"dwso.window";
constexpr UINT_PTR kFrameTimer = 1;
// Posted to the window: events wait for delivery, the screen decided to quit, the icon of the notification area asks
// for something, and the screen wants the window hidden or shown.
constexpr UINT kEventsMessage = WM_APP;
constexpr UINT kCloseMessage = WM_APP + 1;
constexpr UINT kTrayMessage = WM_APP + 2;
constexpr UINT kHideMessage = WM_APP + 3;
constexpr UINT kShowMessage = WM_APP + 4;
// More rows than any pane has, so that the scrolling takes a whole page.
constexpr float kPageRows = 10000;

// VK_PROCESSKEY, a key that the input method takes, gives Other, which nothing acts on.
Key toKey(WPARAM code) {
    switch (code) {
        case VK_LEFT: return Key::Left;
        case VK_RIGHT: return Key::Right;
        case VK_HOME: return Key::Home;
        case VK_END: return Key::End;
        case VK_BACK: return Key::Backspace;
        case VK_DELETE: return Key::Delete;
        case 'A': return Key::A;
        case 'C': return Key::C;
        case 'V': return Key::V;
        case 'X': return Key::X;
        case 'Y': return Key::Y;
        case 'Z': return Key::Z;
        case VK_UP: return Key::Up;
        case VK_DOWN: return Key::Down;
        case VK_PRIOR: return Key::PageUp;
        case VK_NEXT: return Key::PageDown;
        case VK_TAB: return Key::Tab;
        case VK_RETURN: return Key::Enter;
        case VK_ESCAPE: return Key::Escape;
        case VK_SPACE: return Key::Space;
        case VK_F1: return Key::F1;
        case VK_F2: return Key::F2;
        case VK_F10: return Key::F10;
        case VK_APPS: return Key::Menu;
        case 'N': return Key::N;
        case 'Q': return Key::Q;
        case VK_OEM_COMMA: return Key::Comma;
        default: return Key::Other;
    }
}

const wchar_t* cursorName(CursorKind kind) {
    switch (kind) {
        case CursorKind::IBeam: return IDC_IBEAM;
        case CursorKind::ResizeHorizontal: return IDC_SIZEWE;
        case CursorKind::ResizeVertical: return IDC_SIZENS;
        case CursorKind::Arrow: break;
    }
    return IDC_ARROW;
}

POINT pointOf(LPARAM lparam) { return {.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)}; }

Renderer rendererOf(Drawing drawing) { return drawing == Drawing::Gpu ? Renderer::Hardware : Renderer::Software; }

unsigned bitOf(Button button) { return button == Button::Left ? 1U : 2U; }

// The message of Windows for an error code, to stand inside a sentence, with the code behind it. errorText has no text
// for the codes of Direct3D.
std::string reasonOf(HRESULT code) {
    std::array<wchar_t, 512> buffer{};
    const DWORD length =
            ::FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                             static_cast<DWORD>(code), 0, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr);
    std::u16string text(buffer.data(), buffer.data() + length);
    // It ends as a sentence, in the language of Windows, and with a line break.
    while (!text.empty() && std::u16string_view(u" \r\n.\u3002").contains(text.back())) text.pop_back();
    const std::string number = std::format("0x{:08X}", static_cast<uint32_t>(code));
    return text.empty() ? "error " + number : std::format("{} ({})", toUtf8(text), number);
}

// The icon of the program: the symbol of a download, as the title bar of the screen has it, in the accent colour.
wil::unique_hicon programIcon(D2DCanvas& canvas, bool dark, int pixels) {
    return makeIcon(canvas, IconName::Downloading, (dark ? tokens::kDark : tokens::kLight).accent, pixels);
}

// Of the hit test of a message of the frame.
std::optional<CaptionButton> buttonOf(WPARAM hit) {
    switch (hit) {
        case HTMINBUTTON: return CaptionButton::Minimise;
        case HTMAXBUTTON: return CaptionButton::Maximise;
        case HTCLOSE: return CaptionButton::Close;
        default: return std::nullopt;
    }
}

}  // namespace

UINT wheelSetting(bool horizontal) {
    UINT amount = 3;  // what Windows has unless it is changed
    ::SystemParametersInfoW(horizontal ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES, 0, &amount, 0);
    return amount;
}

void drawFrame(const std::function<FrameResult()>& draw, const std::function<void()>& rebuild) {
    if (draw() == FrameResult::Shown) return;
    rebuild();
    if (draw() == FrameResult::DeviceLost) throw std::runtime_error("the graphics device was lost twice in a row");
}

Window::Window(const wchar_t* title, SIZE client_size, Renderer renderer, WindowServices services, Caption caption)
    : services_(std::move(services)), renderer_(renderer), caption_(caption) {
    static const ATOM window_class = [] {
        WNDCLASSEXW description{};
        description.cbSize = sizeof(description);
        description.lpfnWndProc = &Window::procedure;
        description.hInstance = ::GetModuleHandleW(nullptr);
        description.lpszClassName = kClassName;
        const ATOM atom = ::RegisterClassExW(&description);
        THROW_LAST_ERROR_IF(atom == 0);
        return atom;
    }();
    THROW_LAST_ERROR_IF_NULL(::CreateWindowExW(0, MAKEINTATOM(window_class), title, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, nullptr, nullptr,
                                               ::GetModuleHandleW(nullptr), this));
    post_to_ = window_;  // no other thread has the object yet
    input_ = services_.input(window_);
    syncInput();

    // Only now is it known on which monitor, and so at which scaling, the window is.
    dpi_ = ::GetDpiForWindow(window_);
    const auto pixels = [this](LONG length) {
        return ::MulDiv(length, static_cast<int>(dpi_), USER_DEFAULT_SCREEN_DPI);
    };
    const SIZE outer = windowSize({.cx = pixels(client_size.cx), .cy = pixels(client_size.cy)}, dpi_);
    // The frame is worked out anew, now that the window can answer for it.
    THROW_IF_WIN32_BOOL_FALSE(::SetWindowPos(window_, nullptr, 0, 0, outer.cx, outer.cy,
                                             SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    placement_ = {.size = client_size};
}

Window::~Window() {
    // A screen is made after its window and so is gone by now.
    screen_ = nullptr;
    // The messages that this sends still reach the members.
    if (window_ != nullptr) ::DestroyWindow(window_);
}

void Window::place(std::optional<SIZE> saved, bool maximised) {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (window_ == nullptr || !::GetMonitorInfoW(::MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor)) {
        return;
    }
    const RECT& work = monitor.rcWork;
    const SIZE units = initialSize(saved, {.cx = work.right - work.left, .cy = work.bottom - work.top}, dpi_);
    const auto pixels = [this](LONG length) {
        return ::MulDiv(length, static_cast<int>(dpi_), USER_DEFAULT_SCREEN_DPI);
    };
    const SIZE outer = windowSize({.cx = pixels(units.cx), .cy = pixels(units.cy)}, dpi_);
    RECT area{};
    ::GetWindowRect(window_, &area);
    const LONG x = std::max(work.left, std::min(area.left, work.right - outer.cx));
    const LONG y = std::max(work.top, std::min(area.top, work.bottom - outer.cy));
    ::SetWindowPos(window_, nullptr, x, y, outer.cx, outer.cy, SWP_NOZORDER | SWP_NOACTIVATE);
    // Noted last, because the call above can report the window as restored.
    placement_ = {.size = units, .maximised = maximised};
}

void Window::show() {
    if (window_ == nullptr) return;
    const bool maximised = placement_.maximised;
    ::ShowWindow(window_, maximised ? SW_SHOWMAXIMIZED : SW_SHOWDEFAULT);
    // The first call of a program that was given startup information can show the window as that says instead. The
    // next one is taken as given.
    if (maximised && !::IsZoomed(window_) && !::IsIconic(window_)) ::ShowWindow(window_, SW_SHOWMAXIMIZED);
}

SIZE Window::windowSize(SIZE client, UINT dpi) const {
    RECT area{.left = 0, .top = 0, .right = client.cx, .bottom = client.cy};
    THROW_IF_WIN32_BOOL_FALSE(::AdjustWindowRectExForDpi(&area, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi));
    // An own title bar is in the client area.
    if (caption_ == Caption::Own) area.top = 0;
    return {.cx = area.right - area.left, .cy = area.bottom - area.top};
}

void Window::attach(Screen& screen) {
    screen_ = &screen;
    screen.setSystemDark(services_.system_dark());
    screen.setShellState(shell_);
    afterScreen();
    requestRedraw();
}

void Window::post(UiEvent event) {
    const std::scoped_lock lock(mutex_);
    if (post_to_ == nullptr) return;
    events_.push_back(std::move(event));
    // A post can fail when the queue of the thread is full; the next event then tries again.
    if (!wake_posted_) wake_posted_ = ::PostMessageW(post_to_, kEventsMessage, 0, 0) != 0;
}

void Window::setOnEvent(std::function<void(UiEvent)> handler) {
    on_event_ = std::move(handler);
    const std::scoped_lock lock(mutex_);
    // Events that came while nothing took them.
    if (post_to_ != nullptr && !events_.empty()) {
        wake_posted_ = ::PostMessageW(post_to_, kEventsMessage, 0, 0) != 0;
    }
}

void Window::deliverEvents() {
    {
        const std::scoped_lock lock(mutex_);
        wake_posted_ = false;
    }
    // One at a time, so that a handler that runs a message loop, which delivers again, keeps their order.
    while (on_event_ && failure_.empty()) {
        std::optional<UiEvent> event;
        {
            const std::scoped_lock lock(mutex_);
            if (events_.empty()) return;
            event = std::move(events_.front());
            events_.pop_front();
        }
        on_event_(std::move(*event));
        afterScreen();
    }
}

void Window::setRenderer(Renderer renderer) {
    renderer_ = renderer;
    chain_.reset();  // before the canvas, whose device it belongs to
    canvas_.reset();
    requestRedraw();
}

std::expected<std::unique_ptr<D2DCanvas>, std::string> Window::makeCanvas(Renderer renderer) const {
    try {
        return services_.make_canvas(renderer);
    } catch (const wil::ResultException& error) {
        // Not what(), which names source files of the machine that built the program.
        return std::unexpected(reasonOf(error.GetErrorCode()));
    } catch (const std::exception& error) {
        return std::unexpected(std::string(error.what()));
    }
}

std::expected<void, std::string> Window::checkDrawing(Drawing drawing) {
    const Renderer wanted = rendererOf(drawing);
    if (canvas_ && wanted == renderer_) return {};  // it is in use
    if (const auto made = makeCanvas(wanted); !made) return std::unexpected(made.error());
    return {};
}

std::expected<void, std::string> Window::setDrawing(Drawing drawing) {
    const Renderer wanted = rendererOf(drawing);
    if (wanted == renderer_) return {};
    if (canvas_) {
        auto made = makeCanvas(wanted);
        if (!made) return std::unexpected(std::move(made.error()));
        // The next frame makes the chain: a window takes no second one while the old canvas has not destroyed its own.
        chain_.reset();
        canvas_ = std::move(*made);
        requestRedraw();
    }
    renderer_ = wanted;
    return {};
}

std::expected<void, std::string> Window::acceptDrops() {
    if (window_ == nullptr || takes_drops_) return {};
    // The screen is left alone after a failure, as in onMessage().
    const auto usable = [this] { return screen_ != nullptr && failure_.empty(); };
    DropHooks hooks;
    hooks.accepts = [this, usable] { return usable() && screen_->acceptsDrop(); };
    hooks.over = [this, usable](POINT at) {
        if (!usable()) return;
        screen_->dragOver(fromScreen(at));
        afterScreen();
    };
    hooks.leave = [this, usable] {
        if (!usable()) return;
        screen_->dragLeave();
        afterScreen();
    };
    hooks.drop = [this, usable](POINT at, DroppedData data) {
        if (!usable()) return;
        screen_->drop(fromScreen(at), std::move(data));
        afterScreen();
    };
    hooks.failed = [this](const char* why) { fail(why); };
    // Windows keeps its own reference to the target until it is revoked.
    const wil::com_ptr<IDropTarget> target = makeDropTarget(std::move(hooks));
    if (const HRESULT result = services_.register_drop(window_, target.get()); FAILED(result)) {
        return std::unexpected(reasonOf(result));
    }
    takes_drops_ = true;
    return {};
}

std::optional<std::chrono::milliseconds> Window::caretBlinkInterval() {
    const UINT time = ::GetCaretBlinkTime();
    if (time == 0 || time == INFINITE) return std::nullopt;
    return std::chrono::milliseconds(time);
}

std::optional<std::string> Window::readClipboard() {
    const auto clipboard = wil::open_clipboard(window_);
    if (!clipboard) return std::nullopt;
    const HANDLE data = ::GetClipboardData(CF_UNICODETEXT);
    if (data == nullptr) return std::nullopt;
    const void* memory = ::GlobalLock(data);
    if (memory == nullptr) return std::nullopt;
    const auto unlock = wil::scope_exit([data] { ::GlobalUnlock(data); });
    // Another program may have left out the terminator, so the size of the memory limits the text.
    const std::u16string_view all(static_cast<const char16_t*>(memory), ::GlobalSize(data) / sizeof(char16_t));
    return toUtf8(all.substr(0, all.find(u'\0')));
}

bool Window::writeClipboard(std::string_view text) {
    // Filled before the clipboard is emptied, so that a failure leaves what is there.
    const std::u16string wide = toUtf16(text);
    const size_t size = (wide.size() + 1) * sizeof(char16_t);
    wil::unique_hglobal memory(::GlobalAlloc(GMEM_MOVEABLE, size));
    if (!memory) return false;
    void* const copy = ::GlobalLock(memory.get());
    if (copy == nullptr) return false;
    std::memcpy(copy, wide.c_str(), size);
    ::GlobalUnlock(memory.get());

    const auto clipboard = wil::open_clipboard(window_);
    if (!clipboard || !::EmptyClipboard()) return false;
    if (::SetClipboardData(CF_UNICODETEXT, memory.get()) == nullptr) return false;
    memory.release();  // the clipboard owns it now
    return true;
}

void Window::requestRedraw() {
    // With a null handle, InvalidateRect would redraw every window of the desktop.
    if (window_ != nullptr) ::InvalidateRect(window_, nullptr, FALSE);
}

void Window::finishComposition(CompositionEnd how) {
    if (window_ != nullptr) input_->finish(how);
}

void Window::closeWindow() {
    // A menu of the icon handles messages until it is closed, and would keep the program from ending.
    if (tray_) tray_->endMenu();
    // Not destroyed here: the screen that asks for it is in the middle of handling a message.
    if (window_ != nullptr) ::PostMessageW(window_, kCloseMessage, 0, 0);
}

void Window::setTray(std::optional<TrayContent> content) {
    if (!services_.tray || window_ == nullptr) return;
    if (!content) {
        tray_.reset();
        return;
    }
    if (!tray_) {
        // Posted, because the screen can be in the middle of the call that leads here.
        tray_ = std::make_unique<Tray>(
                services_.notify_icon,
                [window = window_](TrayCommand command) {
                    ::PostMessageW(window, kTrayMessage, static_cast<WPARAM>(command), 0);
                },
                // Before the first frame there is no canvas; the icon is made with that frame.
                [this](bool dark, int pixels) {
                    return canvas_ ? programIcon(*canvas_, dark, pixels) : wil::unique_hicon();
                });
    }
    tray_->show(*content);
}

void Window::hideWindow() {
    if (services_.tray && window_ != nullptr) ::PostMessageW(window_, kHideMessage, 0, 0);
}

void Window::showWindow() {
    if (services_.tray && window_ != nullptr) ::PostMessageW(window_, kShowMessage, 0, 0);
}

void Window::bringToFront() {
    if (::IsIconic(window_)) {
        ::ShowWindow(window_, SW_RESTORE);
    } else if (!::IsWindowVisible(window_)) {
        // Before it is seen, so that it does not show what it had when it was hidden.
        drawNow();
        if (!failure_.empty()) return;
        ::ShowWindow(window_, SW_SHOW);
    }
    ::SetForegroundWindow(window_);
}

LRESULT CALLBACK Window::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
        auto* const created = static_cast<Window*>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams);
        created->window_ = window;
        ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
    }
    auto* const self = reinterpret_cast<Window*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self == nullptr) return ::DefWindowProcW(window, message, wparam, lparam);
    // An exception must not leave a window procedure.
    try {
        return self->onMessage(message, wparam, lparam);
    } catch (const std::exception& error) {
        self->fail(error.what());
    } catch (...) {
        self->fail("an exception of an unknown type");
    }
    return 0;
}

void Window::fail(const char* why) {
    if (failure_.empty()) failure_ = why;
    closeWindow();
}

LRESULT Window::onMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    const HWND window = window_;
    // After a failure the screen is left alone, because what threw can be half done. Only the end of the window is
    // still handled.
    if (!failure_.empty() && message != kCloseMessage && message != WM_DESTROY && message != WM_NCDESTROY) {
        return ::DefWindowProcW(window, message, wparam, lparam);
    }
    switch (message) {
        case WM_PAINT: paint(); return 0;
        case WM_ERASEBKGND: return 1;  // paint draws every pixel
        case WM_SIZE:
            requestRedraw();
            if (wparam == SIZE_RESTORED || wparam == SIZE_MAXIMIZED) {
                shell_.maximised = wparam == SIZE_MAXIMIZED;
                placement_.maximised = shell_.maximised;
                if (wparam == SIZE_RESTORED && LOWORD(lparam) != 0 && HIWORD(lparam) != 0) {
                    const auto units = [this](int pixels) {
                        return ::MulDiv(pixels, USER_DEFAULT_SCREEN_DPI, static_cast<int>(dpi_));
                    };
                    placement_.size = {.cx = units(LOWORD(lparam)), .cy = units(HIWORD(lparam))};
                }
                pushShellState();
            }
            placeCandidateWindow();
            return 0;
        case WM_DPICHANGED: {
            dpi_ = HIWORD(wparam);
            const RECT& area = *reinterpret_cast<const RECT*>(lparam);
            ::SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
            if (screen_ != nullptr) screen_->fontsChanged();
            afterScreen();
            requestRedraw();
            placeCandidateWindow();
            ::UpdateWindow(window);
            return 0;
        }
        case WM_TIMER:
            if (wparam != kFrameTimer) break;
            // The frame starts the timer again if something is still to come.
            ::KillTimer(window, kFrameTimer);
            requestRedraw();
            return 0;
        case WM_SETFOCUS:
            has_focus_ = true;
            shell_.active = true;
            pushShellState();
            return 0;
        case WM_KILLFOCUS:
            high_surrogate_ = 0;
            alt_alone_ = false;
            shell_.active = false;
            // While the input method still belongs to the field, so that the screen can complete what is composed.
            pushShellState();
            has_focus_ = false;
            syncInput();
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            // A repeat of Alt leaves what its first press said.
            if (wparam != VK_MENU) {
                alt_alone_ = false;
            } else if ((HIWORD(lparam) & KF_REPEAT) == 0) {
                alt_alone_ = message == WM_SYSKEYDOWN;
            }
            // Alt itself always reaches DefWindowProcW, which makes SC_KEYMENU of its tap.
            if (onKey(wparam, lparam) && wparam != VK_MENU) return 0;
            break;
        case WM_CHAR: onCharacter(static_cast<char16_t>(wparam)); return 0;
        case WM_SYSCOMMAND:
            // Alt alone or F10. DefWindowProcW would take the keys for the system menu.
            if ((wparam & 0xFFF0) == SC_KEYMENU && lparam == 0) {
                // Not every such message is a tap: Alt can have been held for another key or the pointer.
                if (std::exchange(alt_alone_, false) && screen_ != nullptr) {
                    screen_->menuKey();
                    afterScreen();
                }
                return 0;
            }
            break;
        case WM_IME_SETCONTEXT:
            // The field shows the composition itself.
            lparam &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
            break;
        // DefWindowProcW would open a composition window, and would send the result again as WM_CHAR.
        case WM_IME_STARTCOMPOSITION: {
            TextField* const field = focusedField();
            if (field == nullptr) break;
            field->startComposition();
            placeCandidateWindow();
            afterScreen();
            return 0;
        }
        case WM_IME_COMPOSITION: {
            TextField* const field = focusedField();
            if (field == nullptr) break;
            onComposition(*field, lparam);
            placeCandidateWindow();
            afterScreen();
            return 0;
        }
        case WM_IME_ENDCOMPOSITION: {
            TextField* const field = focusedField();
            if (field == nullptr) break;
            field->endComposition();
            afterScreen();
            return 0;
        }
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
        case WM_NCRBUTTONDOWN:
        case WM_NCMBUTTONDOWN: alt_alone_ = false; break;
        case WM_LBUTTONDOWN: onPointerDown(Button::Left, lparam); return 0;
        case WM_RBUTTONDOWN: onPointerDown(Button::Right, lparam); return 0;
        case WM_LBUTTONUP: onPointerUp(Button::Left, lparam); return 0;
        case WM_RBUTTONUP: onPointerUp(Button::Right, lparam); return 0;
        case WM_MOUSEMOVE: {
            if (screen_ == nullptr) return 0;
            TRACKMOUSEEVENT leave{};
            leave.cbSize = sizeof(leave);
            leave.dwFlags = TME_LEAVE;
            leave.hwndTrack = window;
            ::TrackMouseEvent(&leave);
            screen_->pointerMove(toUnits(pointOf(lparam)));
            afterScreen();
            return 0;
        }
        case WM_MOUSELEAVE:
            if (screen_ != nullptr) screen_->pointerLeave();
            afterScreen();
            return 0;
        case WM_CAPTURECHANGED:
            // Also sent for the release of this window, when no button is down any more.
            if (buttons_ == 0) return 0;
            buttons_ = 0;
            if (screen_ != nullptr) screen_->captureLost();
            afterScreen();
            return 0;
        case WM_MOUSEWHEEL: onWheel(false, wparam, lparam); return 0;
        case WM_MOUSEHWHEEL: onWheel(true, wparam, lparam); return 0;
        case WM_SETCURSOR: {
            if (LOWORD(lparam) != HTCLIENT || screen_ == nullptr) break;
            POINT pixel{};
            ::GetCursorPos(&pixel);
            ::ScreenToClient(window, &pixel);
            ::SetCursor(::LoadCursorW(nullptr, cursorName(screen_->cursorAt(toUnits(pixel)))));
            return TRUE;
        }
        case WM_CLOSE:
            if (screen_ == nullptr) break;
            screen_->requestClose();
            afterScreen();
            return 0;
        // Never held up, and the screen is not asked whatever the setting says: nobody may be there to answer.
        case WM_QUERYENDSESSION: return TRUE;
        case WM_ENDSESSION:
            // False: the log-off was cancelled.
            if (wparam == FALSE) return 0;
            services_.session_end();
            closeWindow();
            return 0;
        case WM_SETTINGCHANGE: {
            if (screen_ == nullptr) break;
            const auto* const what = reinterpret_cast<const wchar_t*>(lparam);
            if (what != nullptr && std::wstring_view(what) == L"ImmersiveColorSet") {
                screen_->setSystemDark(services_.system_dark());
            } else if (wparam == SPI_SETNONCLIENTMETRICS) {
                screen_->fontsChanged();  // of which the message font is one
            } else {
                break;
            }
            afterScreen();
            requestRedraw();
            return 0;
        }
        case WM_NCCALCSIZE:
            if (caption_ != Caption::Own) break;
            return onCalcSize(wparam, lparam);
        case WM_NCHITTEST:
            if (caption_ != Caption::Own) break;
            return onHitTest(wparam, lparam);
        case WM_GETMINMAXINFO: {
            if (caption_ != Caption::Own) break;
            // Also comes while the window is made, before its scaling is kept.
            const UINT dpi = ::GetDpiForWindow(window);
            const auto pixels = [dpi](float length) {
                return ::MulDiv(static_cast<int>(length), static_cast<int>(dpi), USER_DEFAULT_SCREEN_DPI);
            };
            const SIZE least = windowSize({.cx = pixels(tokens::kComfortable.window_min_width),
                                           .cy = pixels(tokens::kComfortable.window_min_height)},
                                          dpi);
            reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = {.x = least.cx, .y = least.cy};
            return 0;
        }
        case WM_NCMOUSEMOVE: {
            if (caption_ != Caption::Own) break;
            const std::optional<CaptionButton> hovered = buttonOf(wparam);
            if (hovered) {
                TRACKMOUSEEVENT leave{};
                leave.cbSize = sizeof(leave);
                leave.dwFlags = TME_LEAVE | TME_NONCLIENT;
                leave.hwndTrack = window;
                ::TrackMouseEvent(&leave);
            }
            showCaptionPointer(hovered, hovered ? shell_.pressed : std::nullopt);
            break;
        }
        case WM_NCMOUSELEAVE:
            if (caption_ == Caption::Own) showCaptionPointer(std::nullopt, std::nullopt);
            break;
        // The buttons of the screen are not passed on: Windows would draw its own over them.
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK: {
            alt_alone_ = false;
            const std::optional<CaptionButton> button = buttonOf(wparam);
            if (caption_ != Caption::Own || !button) break;
            showCaptionPointer(button, button);
            return 0;
        }
        case WM_NCLBUTTONUP: {
            const std::optional<CaptionButton> button = buttonOf(wparam);
            if (caption_ != Caption::Own || !button) break;
            const bool clicked = shell_.pressed == button;
            showCaptionPointer(button, std::nullopt);
            if (clicked) {
                WPARAM command = SC_CLOSE;
                if (button == CaptionButton::Minimise) command = SC_MINIMIZE;
                if (button == CaptionButton::Maximise) command = ::IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE;
                ::PostMessageW(window, WM_SYSCOMMAND, command, lparam);
            }
            return 0;
        }
        case WM_NCRBUTTONUP:
            if (caption_ != Caption::Own || (wparam != HTCAPTION && wparam != HTSYSMENU)) break;
            openSystemMenu(window, pointOf(lparam));
            return 0;
        case kCloseMessage: ::DestroyWindow(window); return 0;
        case kEventsMessage: deliverEvents(); return 0;
        case kTrayMessage:
            if (screen_ != nullptr) screen_->trayCommand(static_cast<TrayCommand>(wparam));
            afterScreen();
            return 0;
        case kHideMessage: ::ShowWindow(window, SW_HIDE); return 0;
        case kShowMessage: bringToFront(); return 0;
        case WM_DESTROY: {
            tray_.reset();  // the icon goes with the window
            // While the window still exists.
            if (std::exchange(takes_drops_, false)) services_.revoke_drop(window);
            {
                const std::scoped_lock lock(mutex_);
                post_to_ = nullptr;
                events_.clear();
            }
            chain_.reset();  // it belongs to the window
            return 0;
        }
        case WM_NCDESTROY:
            ::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            window_ = nullptr;
            break;
        default: break;
    }
    return ::DefWindowProcW(window, message, wparam, lparam);
}

LRESULT Window::onCalcSize(WPARAM wparam, LPARAM lparam) {
    // With a true wparam lparam points to NCCALCSIZE_PARAMS, whose first rectangle is where it points with a false one.
    RECT& client = *reinterpret_cast<RECT*>(lparam);
    const RECT proposed = client;
    const LRESULT result = ::DefWindowProcW(window_, WM_NCCALCSIZE, wparam, lparam);
    if (result != 0) return result;
    const bool maximised = ::IsZoomed(window_) != FALSE;
    client = clientRect(proposed, client, maximised, resizeBorder(::GetDpiForWindow(window_)),
                        maximised ? hiddenTaskbar(window_) : std::nullopt);
    return 0;
}

LRESULT Window::onHitTest(WPARAM wparam, LPARAM lparam) {
    // The borders at the other three sides are still those of Windows.
    const LRESULT by_windows = ::DefWindowProcW(window_, WM_NCHITTEST, wparam, lparam);
    if (by_windows != HTCLIENT || screen_ == nullptr) return by_windows;
    POINT pixel = pointOf(lparam);
    ::ScreenToClient(window_, &pixel);
    const int edge = ::IsZoomed(window_) ? 0 : resizeBorder(dpi_);
    const float edge_height = toUnits({.x = 0, .y = edge}).y;
    switch (hitTest(screen_->titleZones(), toUnits(pixel), edge_height, screen_->menuOpen())) {
        case TitlePart::Client: break;
        case TitlePart::TopEdge: return HTTOP;
        case TitlePart::Caption: return HTCAPTION;
        case TitlePart::Icon: return HTSYSMENU;
        case TitlePart::Minimise: return HTMINBUTTON;
        case TitlePart::Maximise: return HTMAXBUTTON;
        case TitlePart::Close: return HTCLOSE;
    }
    return HTCLIENT;
}

void Window::showCaptionPointer(std::optional<CaptionButton> hovered, std::optional<CaptionButton> pressed) {
    if (shell_.hovered == hovered && shell_.pressed == pressed) return;
    shell_.hovered = hovered;
    shell_.pressed = pressed;
    pushShellState();
}

bool Window::onKey(WPARAM key, LPARAM lparam) {
    if (screen_ == nullptr) return false;
    const bool handled = screen_->keyDown({.key = toKey(key),
                                           .shift = services_.key_down(VK_SHIFT),
                                           .ctrl = services_.key_down(VK_CONTROL),
                                           .alt = services_.key_down(VK_MENU),
                                           .repeat = (HIWORD(lparam) & KF_REPEAT) != 0});
    // TranslateMessage has queued the character of this key already. The screen took the key, so the character must not
    // reach a field that the key gave the focus.
    if (handled) {
        MSG character{};
        ::PeekMessageW(&character, window_, WM_CHAR, WM_CHAR, PM_REMOVE);
    }
    afterScreen();
    return handled;
}

void Window::onCharacter(char16_t unit) {
    if (IS_HIGH_SURROGATE(unit)) {
        high_surrogate_ = unit;
        return;
    }
    std::u16string text;
    if (high_surrogate_ != 0) text.push_back(std::exchange(high_surrogate_, u'\0'));
    text.push_back(unit);
    if (screen_ == nullptr) return;
    if (TextField* const field = focusedField()) {
        field->insertText(toUtf8(text));
    } else {
        screen_->typed(toUtf8(text));
    }
    afterScreen();
}

void Window::onComposition(TextField& field, LPARAM flags) {
    // The result first: a composition in the same message comes after it.
    if ((flags & GCS_RESULTSTR) != 0) field.commitComposition(toUtf8(input_->result()));
    // No flag at all means that the composition was dropped. A move to another clause can come without GCS_COMPSTR.
    if (flags != 0 && (flags & (GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS)) == 0) return;
    Composition composition;
    if (flags != 0) {
        composition = toComposition(input_->composition(), input_->attributes(), input_->clauses(), input_->cursor());
    }
    // An empty one must not start a composition, which no message might end.
    if (field.composing() || !composition.text.empty()) field.updateComposition(std::move(composition));
}

void Window::onPointerDown(Button button, LPARAM lparam) {
    alt_alone_ = false;
    if (screen_ == nullptr) return;
    const POINT pixel = pointOf(lparam);
    int clicks = 1;
    if (button == Button::Left) {
        // Windows has no message for a third click, so the clicks are counted here.
        const auto time = static_cast<DWORD>(::GetMessageTime());
        const bool repeated =
                click_count_ > 0 && click_count_ < 3 && time - click_time_ <= ::GetDoubleClickTime() &&
                std::abs(pixel.x - click_position_.x) <= ::GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi_) / 2 &&
                std::abs(pixel.y - click_position_.y) <= ::GetSystemMetricsForDpi(SM_CYDOUBLECLK, dpi_) / 2;
        click_count_ = repeated ? click_count_ + 1 : 1;
        click_time_ = time;
        click_position_ = pixel;
        clicks = click_count_;
    }
    // The pointer is followed outside the window while a button is down.
    if (buttons_ == 0) ::SetCapture(window_);
    buttons_ |= bitOf(button);
    screen_->pointerDown(button, {.position = toUnits(pixel),
                                  .shift = services_.key_down(VK_SHIFT),
                                  .click_count = clicks,
                                  .ctrl = services_.key_down(VK_CONTROL)});
    afterScreen();
}

void Window::onPointerUp(Button button, LPARAM lparam) {
    buttons_ &= ~bitOf(button);
    if (screen_ != nullptr) screen_->pointerUp(button, toUnits(pointOf(lparam)));
    afterScreen();
    if (buttons_ == 0) ::ReleaseCapture();
}

void Window::onWheel(bool horizontal, WPARAM wparam, LPARAM lparam) {
    alt_alone_ = false;
    if (screen_ == nullptr) return;
    // Of the wheel, the pointer is in the coordinates of the screen.
    POINT pixel = pointOf(lparam);
    ::ScreenToClient(window_, &pixel);
    const float notches = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA;
    // With Shift the wheel goes sideways: away from the user is to the left, as it is up.
    const bool turned = !horizontal && services_.key_down(VK_SHIFT);
    float x = 0;
    if (horizontal) x = notches;
    if (turned) x = -notches;
    const UINT amount = services_.wheel_lines(horizontal);
    screen_->wheel({.position = toUnits(pixel),
                    .x = x,
                    .y = horizontal || turned ? 0 : notches,
                    .ctrl = services_.key_down(VK_CONTROL),
                    .rows = amount == WHEEL_PAGESCROLL ? kPageRows : static_cast<float>(amount)});
    afterScreen();
}

void Window::paint() {
    const auto painting = wil::BeginPaint(window_);
    drawNow();
}

void Window::drawNow() {
    if (window_ == nullptr || screen_ == nullptr || !failure_.empty()) return;
    RECT client{};
    ::GetClientRect(window_, &client);
    const auto width = static_cast<UINT>(client.right);
    const auto height = static_cast<UINT>(client.bottom);
    if (width == 0 || height == 0) return;  // minimised

    // Asked before drawing: if the caret changes while the screen is drawn, the timer then fires at once.
    const std::optional<std::chrono::milliseconds> before = screen_->untilNextFrame();
    try {
        drawFrame([&] { return renderTo(width, height); },
                  [this] {
                      chain_.reset();
                      canvas_.reset();
                  });
    } catch (const std::exception& error) {
        fail(error.what());
        return;
    }
    syncInput();
    if (dark_border_ != screen_->isDark()) {
        dark_border_ = screen_->isDark();
        setDarkBorder(window_, *dark_border_);
    }
    // After the frame is shown, which they do not delay.
    updateIcons();

    const TextField* const field = focusedField();
    if (has_focus_ && field != nullptr) {
        const RECT caret = toPixels(field->caretRect());
        ::SetCaretPos(caret.left, caret.top);
    }
    // The screen places its fields while it draws, so a position that was taken before can be that of the old layout.
    if (field != nullptr && field->composing()) {
        const RECT composed = toPixels(field->compositionRect());
        if (!::EqualRect(&composed, &candidate_)) placeCandidateWindow();
    }

    std::optional<std::chrono::milliseconds> next = screen_->untilNextFrame();
    if (next && before) next = std::min(*next, *before);
    scheduleFrame(next);
}

void Window::updateIcons() {
    const std::pair<bool, UINT> wanted(screen_->isDark(), dpi_);
    if (icons_for_ == wanted) return;
    // Noted also when they cannot be made, so that this is not tried again with every frame.
    icons_for_ = wanted;
    const auto give = [this](WPARAM which, int metric, wil::unique_hicon& kept) {
        wil::unique_hicon made = programIcon(*canvas_, screen_->isDark(), ::GetSystemMetricsForDpi(metric, dpi_));
        if (!made) return;
        ::SendMessageW(window_, WM_SETICON, which, reinterpret_cast<LPARAM>(made.get()));
        // The one before is destroyed only now that the window no longer has it.
        kept = std::move(made);
    };
    give(ICON_SMALL, SM_CXSMICON, small_icon_);
    give(ICON_BIG, SM_CXICON, big_icon_);
    if (tray_) tray_->completeIcon();
}

FrameResult Window::renderTo(UINT width, UINT height) {
    try {
        if (!canvas_) {
            auto made = makeCanvas(renderer_);
            if (!made) {
                if (renderer_ != Renderer::Hardware) throw std::runtime_error(made.error());
                // Also after a lost device: software drawing is for the user to choose.
                throw std::runtime_error(std::format(
                        "the graphics card cannot be used: {}. \"dwso config set gui.drawing software\" switches to "
                        "software drawing",
                        made.error()));
            }
            canvas_ = std::move(*made);
        }
        if (!chain_) {
            chain_ = std::make_unique<SwapChain>(*canvas_, window_, width, height);
        } else if (const D2D1_SIZE_U size = chain_->backBuffer()->GetPixelSize();
                   size.width != width || size.height != height) {
            chain_->resize(*canvas_, width, height);
        }
        const auto dpi = static_cast<float>(dpi_);
        canvas_->beginDraw(chain_->backBuffer(), dpi, screen_->isDark() ? tokens::kDark.frame : tokens::kLight.frame);
        screen_->draw(*canvas_, {.x = 0,
                                 .y = 0,
                                 .width = static_cast<float>(width) * USER_DEFAULT_SCREEN_DPI / dpi,
                                 .height = static_cast<float>(height) * USER_DEFAULT_SCREEN_DPI / dpi});
        if (canvas_->endDraw() == FrameResult::DeviceLost) return FrameResult::DeviceLost;
        return chain_->present();
    } catch (const wil::ResultException& error) {
        // The calls that prepare a frame report a lost device as well.
        if (!isDeviceLost(error.GetErrorCode())) throw;
        return FrameResult::DeviceLost;
    }
}

void Window::afterScreen() {
    if (window_ == nullptr || screen_ == nullptr) return;
    syncInput();
    scheduleFrame(screen_->untilNextFrame());
}

void Window::pushShellState() {
    if (screen_ != nullptr) screen_->setShellState(shell_);
    afterScreen();
}

void Window::syncInput() {
    if (window_ == nullptr || input_ == nullptr) return;
    const TextField* const field = focusedField();
    const bool enabled = has_focus_ && field != nullptr && field->enabled();
    if (input_enabled_ == enabled && input_field_ == field) return;
    if (input_field_ != field) high_surrogate_ = 0;
    input_field_ = field;
    input_enabled_ = enabled;
    input_->setEnabled(enabled);
    // The field draws its caret itself. This one is never shown: it tells other programs, such as the emoji panel and
    // the magnifier, where the caret is.
    if (enabled) {
        const RECT caret = toPixels(field->caretRect());
        ::CreateCaret(window_, nullptr, caret.right - caret.left, caret.bottom - caret.top);
        ::SetCaretPos(caret.left, caret.top);
    } else {
        ::DestroyCaret();
    }
}

void Window::scheduleFrame(std::optional<std::chrono::milliseconds> wait) {
    if (window_ == nullptr) return;
    if (wait) {
        ::SetTimer(window_, kFrameTimer, static_cast<UINT>(wait->count()), nullptr);
    } else {
        ::KillTimer(window_, kFrameTimer);
    }
}

void Window::placeCandidateWindow() {
    const TextField* const field = focusedField();
    if (window_ == nullptr || field == nullptr || !field->composing()) return;
    candidate_ = toPixels(field->compositionRect());
    input_->setPosition(candidate_);
}

Point Window::fromScreen(POINT pixel) const {
    ::ScreenToClient(window_, &pixel);
    return toUnits(pixel);
}

Point Window::toUnits(POINT pixel) const {
    const float scale = static_cast<float>(dpi_) / USER_DEFAULT_SCREEN_DPI;
    return {.x = static_cast<float>(pixel.x) / scale, .y = static_cast<float>(pixel.y) / scale};
}

RECT Window::toPixels(const Rect& area) const {
    const float scale = static_cast<float>(dpi_) / USER_DEFAULT_SCREEN_DPI;
    const auto pixels = [scale](float length) { return static_cast<LONG>(std::lround(length * scale)); };
    return {.left = pixels(area.x),
            .top = pixels(area.y),
            .right = pixels(area.x + area.width),
            .bottom = pixels(area.y + area.height)};
}

}  // namespace dwso
