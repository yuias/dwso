#ifndef DWSO_PLATFORM_WINDOWS_PROXY_SETTINGS_H_
#define DWSO_PLATFORM_WINDOWS_PROXY_SETTINGS_H_

#include "model/proxy_sources.h"

namespace dwso {

// Below HKEY_CURRENT_USER.
inline constexpr const wchar_t* kInternetSettingsKey =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";

// The proxy variables of the environment of this process, and the proxy settings in the registry key of this name. A
// value that is missing or of another type is empty.
ProxySources readProxySources(const wchar_t* key = kInternetSettingsKey);

}  // namespace dwso

#endif  // DWSO_PLATFORM_WINDOWS_PROXY_SETTINGS_H_
