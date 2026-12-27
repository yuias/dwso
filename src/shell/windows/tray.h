#ifndef DWSO_SHELL_WINDOWS_TRAY_H_
#define DWSO_SHELL_WINDOWS_TRAY_H_

#include <windows.h>

#include <shellapi.h>
#include <wil/resource.h>

#include <functional>
#include <memory>

#include "ui/screen.h"

// The icon of the notification area. It reports to a hidden window of its own on the thread that made it, which has to
// handle messages. That window is a top-level one, because a message-only window is not told when Explorer restarted.

namespace dwso {

// Shell_NotifyIconW, which a test replaces.
using NotifyIcon = std::function<bool(DWORD message, NOTIFYICONDATAW& data)>;

// Makes the icon for a theme, `pixels` wide and high; empty when it cannot be made now.
using TrayIcon = std::function<wil::unique_hicon(bool dark, int pixels)>;

class Tray {
public:
    // The message that Windows is given for the icon.
    static constexpr UINT kCallbackMessage = WM_APP + 1;

    // `post` is given what is asked of the icon. It is called while the icon is at work, so it must not call back into
    // this object. `icon` draws the icon in the size of the scaling of the window of this object; while it gives none,
    // the one of Windows for a program is used. Throws when the window cannot be made.
    Tray(NotifyIcon notify, std::function<void(TrayCommand)> post, TrayIcon icon);
    // Removes the icon, and ends its menu if that is open.
    ~Tray();
    Tray(const Tray&) = delete;
    Tray& operator=(const Tray&) = delete;

    HWND hwnd() const;
    // Shows the icon with this content. When it cannot be added, `post` is given IconGone.
    void show(const TrayContent& content);
    // Draws the icon, when `icon` could not give one so far.
    void completeIcon();
    // Asks the notification area whether it has the icon, and adds a lost one again, or gives `post` IconGone.
    bool ready();
    void endMenu();

private:
    struct State;
    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) noexcept;

    // Shared with the window procedure: the object can be destroyed while its menu is open.
    std::shared_ptr<State> state_;
};

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_TRAY_H_
