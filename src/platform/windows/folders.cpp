#include "platform/windows/folders.h"

#include <windows.h>

#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wil/resource.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

#include "base/paths.h"
#include "base/utf.h"

namespace dwso {
namespace {

std::optional<std::filesystem::path> knownFolder(const KNOWNFOLDERID& id) {
    wil::unique_cotaskmem_string path;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, path.put()))) return std::nullopt;
    return std::filesystem::path(path.get());
}

}  // namespace

std::optional<std::wstring> environmentVariable(const wchar_t* name) {
    std::wstring value(128, L'\0');
    while (true) {
        SetLastError(ERROR_SUCCESS);  // an empty value returns 0 too
        const DWORD length = GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size()));
        if (length == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return std::nullopt;
        // A length that fits is that of the value. Else it is the size that the value needs.
        const bool fits = length < value.size();
        value.resize(length);
        if (fits) return value;
    }
}

std::optional<std::filesystem::path> programPath() {
    std::wstring path(MAX_PATH, L'\0');
    while (true) {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (length == 0) return std::nullopt;
        if (length < path.size()) {
            path.resize(length);
            return std::filesystem::path(std::move(path));
        }
        path.resize(path.size() * 2);
    }
}

std::optional<std::filesystem::path> homeFolder() { return knownFolder(FOLDERID_Profile); }

std::optional<std::filesystem::path> userConfigFolder() { return knownFolder(FOLDERID_RoamingAppData); }

std::optional<std::filesystem::path> localDataFolder() { return knownFolder(FOLDERID_LocalAppData); }

std::optional<std::filesystem::path> downloadsFolder() { return knownFolder(FOLDERID_Downloads); }

bool openFolder(const std::filesystem::path& folder) {
    // The shell can hand the request to an extension that is a COM object.
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return false;
    const auto leave = wil::scope_exit([] { CoUninitialize(); });
    // With a separator at the end it can only be the directory, and not a program beside it that has its name and an
    // extension.
    std::filesystem::path directory = folder / "";
    directory.make_preferred();
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    // The thread has no message loop, so the call must not return before it is done. The caller tells of a failure.
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"explore";
    info.lpFile = directory.c_str();
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) != FALSE;
}

std::filesystem::path defaultDownloadDirectory() {
    if (auto downloads = downloadsFolder()) return std::move(*downloads);
    if (auto home = homeFolder()) return *home / "Downloads";
    return "Downloads";
}

std::optional<std::string> pipeOverride() {
    const auto value = environmentVariable(L"DWSO_PIPE");
    if (!value) return std::nullopt;
    const std::u16string wide(value->begin(), value->end());
    std::string text = toUtf8(wide);
    if (toUtf16(text) != wide) return std::nullopt;
    return text;
}

ConfigDirLookup processConfigDirLookup(std::optional<std::filesystem::path> override_dir) {
    ConfigDirLookup lookup{.override_dir = std::move(override_dir),
                           .program = programPath(),
                           .home = homeFolder(),
                           .user_config = userConfigFolder()};
    if (auto value = environmentVariable(L"DWSO_CONFIG_DIR")) lookup.environment = std::move(*value);
    return lookup;
}

}  // namespace dwso
