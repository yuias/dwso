#ifndef DWSO_TESTS_SHELL_FAKE_AREA_H_
#define DWSO_TESTS_SHELL_FAKE_AREA_H_

#include <windows.h>

#include <utility>

#include "shell/windows/tray.h"

namespace dwso {

// Stands for the notification area, so that no test puts an icon into that of the desktop.
struct FakeArea {
    bool takes = true;  // whether it takes an icon
    bool has = false;

    NotifyIcon notify() {
        return [this](DWORD message, NOTIFYICONDATAW& /*data*/) {
            if (message == NIM_ADD) {
                // As the area, which does not add what it has.
                if (!takes || has) return false;
                has = true;
                return true;
            }
            if (message == NIM_DELETE) return std::exchange(has, false);
            return has;
        };
    }
};

}  // namespace dwso

#endif  // DWSO_TESTS_SHELL_FAKE_AREA_H_
