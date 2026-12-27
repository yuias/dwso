#include "shell/windows/window.h"

#include <imm.h>
#include <windowsx.h>
#include <wil/resource.h>
#include <wil/result.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "base/utf.h"
#include "ui/look.h"

namespace dwso {
namespace {

constexpr wchar_t kClassName[] = L"dwso.window";
constexpr UINT_PTR kCaretTimer = 1;
// --surface of the mock.
constexpr Color kBackgroundColor{.r = 0x1C / 255.0F, .g = 0x1C / 255.0F, .b = 0x1C / 255.0F};

// VK_PROCESSKEY, a key that the input method takes, gives Other, which a field leaves alone.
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
        default: return Key::Other;
    }
}

POINT pointOf(LPARAM lparam) { return {.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)}; }

}  // namespace

Window::Window(const wchar_t* title, float width, float height, Renderer renderer, const InputContextFactory& input,
               KeyState key_down)
    : renderer_(renderer), key_down_(std::move(key_down)) {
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
    input_ = input(window_);
    updateInputEnabled();

    // Only now is it known on which monitor, and so at which scaling, the window is.
    dpi_ = ::GetDpiForWindow(window_);
    const auto pixels = [this](float length) {
        return static_cast<LONG>(std::lround(length * static_cast<float>(dpi_) / USER_DEFAULT_SCREEN_DPI));
    };
    RECT area{.left = 0, .top = 0, .right = pixels(width), .bottom = pixels(height)};
    THROW_IF_WIN32_BOOL_FALSE(::AdjustWindowRectExForDpi(&area, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi_));
    THROW_IF_WIN32_BOOL_FALSE(::SetWindowPos(window_, nullptr, 0, 0, area.right - area.left, area.bottom - area.top,
                                             SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
}

Window::~Window() {
    // The messages that this sends still reach the members.
    if (window_ != nullptr) ::DestroyWindow(window_);
}

TextField& Window::addField() { return fields_.emplace_back(*this); }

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

LRESULT CALLBACK Window::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
        auto* const created = static_cast<Window*>(reinterpret_cast<const CREATESTRUCTW*>(lparam)->lpCreateParams);
        created->window_ = window;
        ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
    }
    auto* const self = reinterpret_cast<Window*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self == nullptr) return ::DefWindowProcW(window, message, wparam, lparam);
    return self->onMessage(message, wparam, lparam);
}

LRESULT Window::onMessage(UINT message, WPARAM wparam, LPARAM lparam) {
    const HWND window = window_;
    switch (message) {
        case WM_PAINT: paint(); return 0;
        case WM_ERASEBKGND: return 1;  // paint draws every pixel
        case WM_SIZE:
            requestRedraw();
            placeCandidateWindow();
            return 0;
        case WM_DPICHANGED: {
            dpi_ = HIWORD(wparam);
            const RECT& area = *reinterpret_cast<const RECT*>(lparam);
            ::SetWindowPos(window, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
            requestRedraw();
            placeCandidateWindow();
            return 0;
        }
        case WM_TIMER:
            if (wparam != kCaretTimer) break;
            // paint starts the timer again if the caret still blinks.
            ::KillTimer(window, kCaretTimer);
            requestRedraw();
            return 0;
        case WM_SETFOCUS:
            has_focus_ = true;
            if (focus_ != nullptr) focus_->setFocused(true);
            updateInputEnabled();
            return 0;
        case WM_KILLFOCUS:
            blurField();
            has_focus_ = false;
            updateInputEnabled();
            return 0;
        case WM_KEYDOWN: {
            const bool shift = key_down_(VK_SHIFT);
            const bool ctrl = key_down_(VK_CONTROL);
            const bool alt = key_down_(VK_MENU);
            if (wparam == VK_TAB && !ctrl && !alt) {
                moveFocusByTab(shift);
                return 0;
            }
            if (focus_ != nullptr &&
                focus_->keyDown({.key = toKey(wparam), .shift = shift, .ctrl = ctrl, .alt = alt})) {
                return 0;
            }
            break;
        }
        case WM_CHAR: onCharacter(static_cast<char16_t>(wparam)); return 0;
        case WM_IME_SETCONTEXT:
            // The field shows the composition itself.
            lparam &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
            break;
        // DefWindowProcW would open a composition window, and would send the result again as WM_CHAR.
        case WM_IME_STARTCOMPOSITION:
            if (focus_ == nullptr) break;
            focus_->startComposition();
            placeCandidateWindow();
            return 0;
        case WM_IME_COMPOSITION:
            if (focus_ == nullptr) break;
            onComposition(lparam);
            placeCandidateWindow();
            return 0;
        case WM_IME_ENDCOMPOSITION:
            if (focus_ == nullptr) break;
            focus_->endComposition();
            return 0;
        case WM_LBUTTONDOWN: onPointerDown(lparam); return 0;
        case WM_MOUSEMOVE: {
            const POINT pixel = pointOf(lparam);
            const TextField* const under = fieldAt(pixel);
            for (TextField& field : fields_) field.setHovered(&field == under);
            TRACKMOUSEEVENT leave{};
            leave.cbSize = sizeof(leave);
            leave.dwFlags = TME_LEAVE;
            leave.hwndTrack = window;
            ::TrackMouseEvent(&leave);
            if (focus_ != nullptr) {
                focus_->pointerMove({.position = toUnits(pixel), .shift = key_down_(VK_SHIFT), .click_count = 1});
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            for (TextField& field : fields_) field.setHovered(false);
            return 0;
        case WM_LBUTTONUP:
            if (focus_ != nullptr) focus_->pointerUp();
            ::ReleaseCapture();
            return 0;
        case WM_CAPTURECHANGED:
            if (focus_ != nullptr) focus_->pointerUp();
            return 0;
        case WM_SETCURSOR: {
            if (LOWORD(lparam) != HTCLIENT) break;
            POINT pixel{};
            ::GetCursorPos(&pixel);
            ::ScreenToClient(window, &pixel);
            const TextField* const field = fieldAt(pixel);
            const CursorKind kind = field != nullptr ? field->cursor() : CursorKind::Arrow;
            ::SetCursor(::LoadCursorW(nullptr, kind == CursorKind::IBeam ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        case WM_DESTROY:
            chain_.reset();  // it belongs to the window
            return 0;
        case WM_NCDESTROY:
            ::SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            window_ = nullptr;
            break;
        default: break;
    }
    return ::DefWindowProcW(window, message, wparam, lparam);
}

void Window::onCharacter(char16_t unit) {
    if (IS_HIGH_SURROGATE(unit)) {
        high_surrogate_ = unit;
        return;
    }
    std::u16string text;
    if (high_surrogate_ != 0) text.push_back(std::exchange(high_surrogate_, u'\0'));
    text.push_back(unit);
    if (focus_ != nullptr) focus_->insertText(toUtf8(text));
}

void Window::onComposition(LPARAM flags) {
    // The result first: a composition in the same message comes after it.
    if ((flags & GCS_RESULTSTR) != 0) focus_->commitComposition(toUtf8(input_->result()));
    // No flag at all means that the composition was dropped. A move to another clause can come without GCS_COMPSTR.
    if (flags != 0 && (flags & (GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS)) == 0) return;
    Composition composition;
    if (flags != 0) {
        composition = toComposition(input_->composition(), input_->attributes(), input_->clauses(), input_->cursor());
    }
    // An empty one must not start a composition, which no message might end.
    if (focus_->composing() || !composition.text.empty()) focus_->updateComposition(std::move(composition));
}

void Window::onPointerDown(LPARAM lparam) {
    // Windows has no message for a third click, so the clicks are counted here.
    const POINT pixel = pointOf(lparam);
    const auto time = static_cast<DWORD>(::GetMessageTime());
    const bool repeated = click_count_ > 0 && click_count_ < 3 && time - click_time_ <= ::GetDoubleClickTime() &&
                          std::abs(pixel.x - click_position_.x) <= ::GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi_) / 2 &&
                          std::abs(pixel.y - click_position_.y) <= ::GetSystemMetricsForDpi(SM_CYDOUBLECLK, dpi_) / 2;
    click_count_ = repeated ? click_count_ + 1 : 1;
    click_time_ = time;
    click_position_ = pixel;

    TextField* const field = fieldAt(pixel);
    moveFocus(field);
    if (field == nullptr) return;
    ::SetCapture(window_);
    field->pointerDown({.position = toUnits(pixel), .shift = key_down_(VK_SHIFT), .click_count = click_count_});
}

void Window::paint() {
    const auto painting = wil::BeginPaint(window_);
    RECT client{};
    ::GetClientRect(window_, &client);
    const auto width = static_cast<UINT>(client.right);
    const auto height = static_cast<UINT>(client.bottom);
    if (width == 0 || height == 0) return;  // minimised

    if (!canvas_) canvas_ = std::make_unique<D2DCanvas>(renderer_);
    if (!chain_) {
        chain_ = std::make_unique<SwapChain>(*canvas_, window_, width, height);
    } else if (const D2D1_SIZE_U size = chain_->backBuffer()->GetPixelSize();
               size.width != width || size.height != height) {
        chain_->resize(*canvas_, width, height);
    }

    // Asked before drawing: if the caret changes while the fields are drawn, the timer then fires at once.
    const std::optional<std::chrono::milliseconds> blink = focus_ != nullptr ? focus_->untilBlink() : std::nullopt;
    canvas_->beginDraw(chain_->backBuffer(), static_cast<float>(dpi_), kBackgroundColor);
    const Look look = makeLook(Gui{}, true);
    for (const TextField& field : fields_) field.draw(*canvas_, look);
    canvas_->endDraw();
    chain_->present();

    if (has_focus_ && focus_ != nullptr) {
        const RECT caret = toPixels(focus_->caretRect());
        ::SetCaretPos(caret.left, caret.top);
    }

    if (blink) {
        ::SetTimer(window_, kCaretTimer, static_cast<UINT>(blink->count()), nullptr);
    } else {
        ::KillTimer(window_, kCaretTimer);
    }
}

TextField* Window::fieldAt(POINT pixel) {
    const Point point = toUnits(pixel);
    const auto it = std::ranges::find_if(fields_, [point](const TextField& field) {
        const Rect& area = field.bounds();
        return field.enabled() && point.x >= area.x && point.x < area.x + area.width && point.y >= area.y &&
               point.y < area.y + area.height;
    });
    return it == fields_.end() ? nullptr : &*it;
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

void Window::moveFocus(TextField* field) {
    if (field == focus_) return;
    blurField();
    focus_ = field;
    if (focus_ != nullptr && has_focus_) focus_->setFocused(true);
    updateInputEnabled();
}

void Window::moveFocusByTab(bool backward) {
    const size_t count = fields_.size();
    if (count == 0) return;
    // Without a focused field, the first step goes to the first field, or backwards to the last one.
    size_t index = backward ? 0 : count - 1;
    for (size_t i = 0; i < count; ++i) {
        if (&fields_[i] == focus_) index = i;
    }
    for (size_t step = 0; step < count; ++step) {
        index = (index + (backward ? count - 1 : 1)) % count;
        if (fields_[index].enabled()) {
            moveFocus(&fields_[index]);
            return;
        }
    }
}

void Window::blurField() {
    high_surrogate_ = 0;
    if (focus_ == nullptr) return;
    // Completed while the field still has the focus, so that the typed text is not lost. The input method answers
    // with messages before the call returns.
    if (focus_->composing()) finishComposition(CompositionEnd::Complete);
    focus_->setFocused(false);
}

void Window::updateInputEnabled() {
    const bool enabled = has_focus_ && focus_ != nullptr && focus_->enabled();
    input_->setEnabled(enabled);
    // The field draws its caret itself. This one is never shown: it tells other programs, such as the emoji panel and
    // the magnifier, where the caret is.
    if (enabled) {
        const RECT caret = toPixels(focus_->caretRect());
        ::CreateCaret(window_, nullptr, caret.right - caret.left, caret.bottom - caret.top);
        ::SetCaretPos(caret.left, caret.top);
    } else {
        ::DestroyCaret();
    }
}

void Window::placeCandidateWindow() {
    if (focus_ == nullptr || !focus_->composing()) return;
    input_->setPosition(toPixels(focus_->compositionRect()));
}

}  // namespace dwso
