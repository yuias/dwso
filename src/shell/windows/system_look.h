#ifndef DWSO_SHELL_WINDOWS_SYSTEM_LOOK_H_
#define DWSO_SHELL_WINDOWS_SYSTEM_LOOK_H_

#include <windows.h>

namespace dwso {

// Whether the user chose the dark mode for programs; not when Windows does not tell.
bool systemUsesDark();

// The border that Windows draws around the window follows what the window shows. Older Windows ignores it.
void setDarkBorder(HWND window, bool dark);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_SYSTEM_LOOK_H_
