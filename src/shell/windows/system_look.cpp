#include "shell/windows/system_look.h"

#include <dwmapi.h>

namespace dwso {

bool systemUsesDark() {
    DWORD light = 1;
    DWORD size = sizeof(light);
    const LSTATUS status =
            ::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                           L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return status == ERROR_SUCCESS && light == 0;
}

void setDarkBorder(HWND window, bool dark) {
    const BOOL value = dark ? TRUE : FALSE;
    ::DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &value, sizeof(value));
}

}  // namespace dwso
