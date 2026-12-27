#include "shell/windows/tray.h"

#include <windowsx.h>
#include <wil/resource.h>
#include <wil/result.h>

#include <algorithm>
#include <exception>
#include <string>
#include <utility>

#include "base/utf.h"

namespace dwso {
namespace {

constexpr wchar_t kClassName[] = L"dwso.tray";
constexpr UINT kIconId = 1;

// The message that Explorer broadcasts when it has made a taskbar, which then has no icons.
UINT taskbarCreatedMessage() {
    static const UINT message = ::RegisterWindowMessageW(L"TaskbarCreated");
    return message;
}

// The entries of the menu are numbered from 1, because 0 says that nothing was chosen.
UINT itemOf(TrayCommand command) { return static_cast<UINT>(command) + 1; }

}  // namespace

struct Tray::State : std::enable_shared_from_this<State> {
    State(NotifyIcon notify_icon, std::function<void(TrayCommand)> post_command, TrayIcon draw_icon)
        : notify(std::move(notify_icon)), post(std::move(post_command)), draw(std::move(draw_icon)) {}

    NotifyIcon notify;
    std::function<void(TrayCommand)> post;
    TrayIcon draw;
    wil::unique_hicon icon;  // none: that of Windows
    HWND window = nullptr;
    TrayContent content{};
    bool used = false;   // the area was asked for the icon, so it may have one even when `added` is false
    bool added = false;  // the area has the icon, as far as is known
    bool in_menu = false;

    bool send(DWORD message, UINT flags) const {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = window;
        data.uID = kIconId;
        data.uFlags = flags;
        data.uCallbackMessage = kCallbackMessage;
        // The one of Windows for a program is shared and not destroyed.
        data.hIcon = icon ? icon.get() : ::LoadIconW(nullptr, IDI_APPLICATION);
        const std::u16string tip = toUtf16(content.tip);
        size_t length = std::min(tip.size(), std::size(data.szTip) - 1);
        // Not between the two halves of a character.
        if (length < tip.size() && length > 0 && IS_HIGH_SURROGATE(tip[length - 1])) --length;
        std::copy_n(tip.begin(), length, data.szTip);
        data.uVersion = NOTIFYICON_VERSION_4;
        return notify(message, data);
    }

    // Draws the icon anew for the theme of the content and a scaling. The one in use goes to `before`, which has to
    // live until the area has been told. False leaves the one in use.
    bool drawIcon(UINT dpi, wil::unique_hicon& before) {
        wil::unique_hicon made = draw(content.dark, ::GetSystemMetricsForDpi(SM_CXSMICON, dpi));
        if (!made) return false;
        before = std::exchange(icon, std::move(made));
        return true;
    }

    bool add() {
        constexpr UINT kFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        used = true;
        added = send(NIM_ADD, kFlags);
        // An icon of an older version would send messages that mean something else.
        if (added && !send(NIM_SETVERSION, kFlags)) {
            send(NIM_DELETE, 0);
            added = false;
        }
        return added;
    }

    // For an icon that may or may not be there. Adding one that is there fails, so it is removed first.
    bool addAgain() {
        added = false;
        send(NIM_DELETE, 0);
        return add();
    }

    // The one way out of every request that failed.
    bool restore() {
        if (addAgain()) return true;
        post(TrayCommand::IconGone);
        return false;
    }

    void showMenu(POINT at) {
        // A second request arrives through the message loop of the menu itself.
        if (in_menu) return;
        const wil::unique_hmenu menu(::CreatePopupMenu());
        if (!menu) return;
        const auto append = [&](TrayCommand command) {
            const std::u16string label = toUtf16(content.labels.at(static_cast<size_t>(command)));
            ::AppendMenuW(menu.get(), MF_STRING, itemOf(command), reinterpret_cast<const wchar_t*>(label.c_str()));
        };
        append(TrayCommand::Open);
        append(TrayCommand::ResumeAll);
        append(TrayCommand::PauseAll);
        ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        append(TrayCommand::Quit);
        ::SetMenuDefaultItem(menu.get(), itemOf(TrayCommand::Open), FALSE);
        // A menu closes by a click elsewhere only for the window in front.
        ::SetForegroundWindow(window);
        const UINT side = ::GetSystemMetrics(SM_MENUDROPALIGNMENT) != 0 ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
        in_menu = true;
        const auto chosen = static_cast<UINT>(::TrackPopupMenu(
                menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | side, at.x, at.y, 0, window, nullptr));
        in_menu = false;
        // The icon can have been removed while the menu was open.
        if (window == nullptr) return;
        // Without a message of its own the next menu would close at once.
        ::PostMessageW(window, WM_NULL, 0, 0);
        if (chosen != 0) post(static_cast<TrayCommand>(chosen - 1));
    }

    LRESULT onMessage(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == kCallbackMessage) {
            // Version 4: the event is in the low word of lparam, and wparam says where on the screen it happened.
            switch (LOWORD(lparam)) {
                case NIN_SELECT:
                case NIN_KEYSELECT: post(TrayCommand::Open); break;
                case WM_CONTEXTMENU: showMenu({.x = GET_X_LPARAM(wparam), .y = GET_Y_LPARAM(wparam)}); break;
                default: break;
            }
            return 0;
        }
        // Also sent when the scaling of the primary monitor changes, and the icon is still there then.
        if (message == taskbarCreatedMessage()) {
            wil::unique_hicon before;
            drawIcon(::GetDpiForWindow(hwnd), before);
            restore();
            return 0;
        }
        if (message == WM_DPICHANGED) {
            wil::unique_hicon before;
            if (drawIcon(HIWORD(wparam), before) && added && !send(NIM_MODIFY, NIF_ICON | NIF_SHOWTIP)) restore();
            return 0;
        }
        // DefWindowProcW would destroy the window, and with it the way back to a hidden one.
        if (message == WM_CLOSE) return 0;
        if (message == WM_NCDESTROY) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            window = nullptr;
            // The destructor has taken note that there is no icon; any other end of the window is a loss.
            if (std::exchange(added, false)) post(TrayCommand::IconGone);
        }
        return ::DefWindowProcW(hwnd, message, wparam, lparam);
    }
};

LRESULT CALLBACK Tray::procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept {
    if (message == WM_NCCREATE) {
        const auto* const created = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        ::SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created->lpCreateParams));
    }
    auto* const found = reinterpret_cast<State*>(::GetWindowLongPtrW(window, GWLP_USERDATA));
    if (found == nullptr) return ::DefWindowProcW(window, message, wparam, lparam);
    // An exception must not leave a window procedure.
    try {
        // Kept while this call runs, which the menu can make outlive the object.
        const std::shared_ptr<State> state = found->shared_from_this();
        return state->onMessage(window, message, wparam, lparam);
    } catch (const std::exception& error) {
        ::OutputDebugStringA(error.what());
    }
    return 0;
}

Tray::Tray(NotifyIcon notify, std::function<void(TrayCommand)> post, TrayIcon icon)
    : state_(std::make_shared<State>(std::move(notify), std::move(post), std::move(icon))) {
    static const ATOM window_class = [] {
        WNDCLASSEXW description{};
        description.cbSize = sizeof(description);
        description.lpfnWndProc = &Tray::procedure;
        description.hInstance = ::GetModuleHandleW(nullptr);
        description.lpszClassName = kClassName;
        const ATOM atom = ::RegisterClassExW(&description);
        THROW_LAST_ERROR_IF(atom == 0);
        return atom;
    }();
    state_->window = ::CreateWindowExW(0, MAKEINTATOM(window_class), nullptr, WS_OVERLAPPED, 0, 0, 0, 0, nullptr,
                                       nullptr, ::GetModuleHandleW(nullptr), state_.get());
    THROW_LAST_ERROR_IF_NULL(state_->window);
    // An elevated process does not get the message of Explorer unless it is let through.
    ::ChangeWindowMessageFilterEx(state_->window, taskbarCreatedMessage(), MSGFLT_ALLOW, nullptr);
}

Tray::~Tray() {
    endMenu();
    // Also when `added` is false: an icon that a failed request took for lost would stay after the process ends.
    if (state_->used) state_->send(NIM_DELETE, 0);
    state_->added = false;
    if (state_->window != nullptr) ::DestroyWindow(state_->window);
}

HWND Tray::hwnd() const { return state_->window; }

void Tray::show(const TrayContent& content) {
    State& state = *state_;
    const bool same_tip = content.tip == state.content.tip;
    const bool same_dark = content.dark == state.content.dark;
    state.content = content;
    wil::unique_hicon before;  // lives until the area has the new one
    const bool drawn = (!state.icon || !same_dark) && state.drawIcon(::GetDpiForWindow(state.window), before);
    const UINT changed = (same_tip ? 0U : NIF_TIP) | (drawn ? NIF_ICON : 0U);
    if (!state.used) {
        if (!state.add()) state.post(TrayCommand::IconGone);
    } else if (!state.added || (changed != 0 && !state.send(NIM_MODIFY, changed | NIF_SHOWTIP))) {
        state.restore();
    }
}

void Tray::completeIcon() {
    // A copy, because show() writes what is kept.
    if (!state_->icon) show(TrayContent(state_->content));
}

bool Tray::ready() {
    // The request changes nothing. Without Explorer nothing tells that the icon is gone.
    if (state_->added && state_->send(NIM_MODIFY, NIF_MESSAGE | NIF_SHOWTIP)) return true;
    return state_->restore();
}

void Tray::endMenu() {
    if (state_->in_menu) ::EndMenu();
}

}  // namespace dwso
