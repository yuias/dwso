#include "platform/windows/proxy_settings.h"

#include <windows.h>

#include <wil/resource.h>

#include <cstdint>
#include <limits>
#include <string>

#include "base/utf.h"
#include "model/proxy_sources.h"
#include "platform/windows/folders.h"

namespace dwso {
namespace {

std::string textOf(const std::wstring& value) { return toUtf8(std::u16string(value.begin(), value.end())); }

// Windows ignores the case of the name, so `all_proxy` is this variable too.
std::string variable(const wchar_t* name) {
    const auto value = environmentVariable(name);
    return value ? textOf(*value) : std::string();
}

std::string stringValue(HKEY key, const wchar_t* name) {
    constexpr DWORD kTypes = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND;
    std::wstring value;
    DWORD bytes = 0;
    LSTATUS status = RegGetValueW(key, nullptr, name, kTypes, nullptr, nullptr, &bytes);
    // Another program can make the value longer between the two calls.
    while (status == ERROR_SUCCESS || status == ERROR_MORE_DATA) {
        value.resize(bytes / sizeof(wchar_t));
        status = RegGetValueW(key, nullptr, name, kTypes, nullptr, value.data(), &bytes);
        if (status != ERROR_SUCCESS) continue;
        value.resize(bytes / sizeof(wchar_t));
        while (value.ends_with(L'\0')) value.pop_back();
        return textOf(value);
    }
    return {};
}

}  // namespace

ProxySources readProxySources(const wchar_t* key) {
    ProxySources sources{.all = variable(L"ALL_PROXY"),
                         .http = variable(L"HTTP_PROXY"),
                         .https = variable(L"HTTPS_PROXY"),
                         .no = variable(L"NO_PROXY")};
    wil::unique_hkey settings;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_QUERY_VALUE, settings.put()) != ERROR_SUCCESS) return sources;

    uint64_t enabled = 0;  // a DWORD fills the low half
    DWORD bytes = sizeof(enabled);
    sources.system_enabled = RegGetValueW(settings.get(), nullptr, L"ProxyEnable", RRF_RT_REG_DWORD | RRF_RT_REG_QWORD,
                                          nullptr, &enabled, &bytes) == ERROR_SUCCESS &&
                             enabled != 0 && enabled <= std::numeric_limits<uint32_t>::max();
    sources.system_server = stringValue(settings.get(), L"ProxyServer");
    sources.system_bypass = stringValue(settings.get(), L"ProxyOverride");
    return sources;
}

}  // namespace dwso
