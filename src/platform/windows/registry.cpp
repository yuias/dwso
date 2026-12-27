#include "platform/windows/registry.h"

#include <windows.h>

#include <wil/resource.h>

#include <expected>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <system_error>

#include "base/error.h"
#include "base/utf.h"

namespace dwso {
namespace {

std::wstring keyName() {
    const std::u16string wide = toUtf16(kBridgeRegistryKey);
    return {wide.begin(), wide.end()};
}

std::unexpected<Error> failure(LSTATUS status) {
    return std::unexpected(Error{std::system_category().message(static_cast<int>(status))});
}

std::optional<std::expected<std::string, Error>> readValue() {
    wil::unique_hkey key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, keyName().c_str(), 0, KEY_QUERY_VALUE, key.put()) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    DWORD size = 0;  // in bytes, with the end of the string
    LSTATUS status = RegGetValueW(key.get(), nullptr, nullptr, RRF_RT_REG_SZ, nullptr, nullptr, &size);
    if (status != ERROR_SUCCESS) return failure(status);
    std::wstring value(size / sizeof(wchar_t), L'\0');
    status = RegGetValueW(key.get(), nullptr, nullptr, RRF_RT_REG_SZ, nullptr, value.data(), &size);
    if (status != ERROR_SUCCESS) return failure(status);
    value.resize(size / sizeof(wchar_t) - 1);
    return toUtf8(std::u16string(value.begin(), value.end()));
}

std::expected<void, Error> writeValue(const std::filesystem::path& manifest) {
    wil::unique_hkey key;
    LSTATUS status = RegCreateKeyExW(HKEY_CURRENT_USER, keyName().c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr,
                                     key.put(), nullptr);
    if (status != ERROR_SUCCESS) return failure(status);
    const std::wstring& value = manifest.native();
    status = RegSetValueExW(key.get(), nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    if (status != ERROR_SUCCESS) return failure(status);
    return {};
}

std::expected<bool, Error> removeKey() {
    const LSTATUS status = RegDeleteTreeW(HKEY_CURRENT_USER, keyName().c_str());
    if (status == ERROR_FILE_NOT_FOUND) return false;
    if (status != ERROR_SUCCESS) return failure(status);
    return true;
}

}  // namespace

BridgeRegistry userBridgeRegistry() { return {.read = readValue, .write = writeValue, .remove = removeKey}; }

}  // namespace dwso
