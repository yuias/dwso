#include "platform/windows/pipe_owner.h"

#include <windows.h>

#include <aclapi.h>
#include <wil/resource.h>

#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <string_view>
#include <system_error>

#include "base/error.h"

namespace dwso {
namespace {

std::unexpected<Error> unverified(std::string_view call, DWORD code) {
    const std::error_code error(static_cast<int>(code), std::system_category());
    return std::unexpected(Error{std::format("could not verify the pipe owner: {}: {}", call, errorText(error))});
}

// Room for TOKEN_USER or TOKEN_OWNER and the SID that follows it.
struct TokenBuffer {
    alignas(TOKEN_USER) std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> bytes{};

    bool read(HANDLE token, TOKEN_INFORMATION_CLASS kind) {
        DWORD length = 0;
        return GetTokenInformation(token, kind, bytes.data(), static_cast<DWORD>(bytes.size()), &length) != FALSE;
    }
};

}  // namespace

OwnerVerdict decideOwner(PSID pipe_owner, PSID own_user, PSID own_default_owner) {
    if (pipe_owner == nullptr || !IsValidSid(pipe_owner)) return OwnerVerdict::OtherOwner;
    if (EqualSid(pipe_owner, own_user) || EqualSid(pipe_owner, own_default_owner)) return OwnerVerdict::Trusted;
    if (IsWellKnownSid(pipe_owner, WinBuiltinAdministratorsSid)) return OwnerVerdict::ElevatedServer;
    return OwnerVerdict::OtherOwner;
}

std::expected<void, Error> checkPipeOwner(HANDLE pipe) {
    wil::unique_handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, token.put())) {
        return unverified("OpenProcessToken", GetLastError());
    }
    TokenBuffer user;
    TokenBuffer default_owner;
    if (!user.read(token.get(), TokenUser) || !default_owner.read(token.get(), TokenOwner)) {
        return unverified("GetTokenInformation", GetLastError());
    }

    PSID owner = nullptr;
    wil::unique_hlocal descriptor;  // holds what `owner` points to
    const DWORD code = GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr,
                                       nullptr, descriptor.put());
    if (code != ERROR_SUCCESS) return unverified("GetSecurityInfo", code);

    switch (decideOwner(owner, reinterpret_cast<const TOKEN_USER*>(user.bytes.data())->User.Sid,
                        reinterpret_cast<const TOKEN_OWNER*>(default_owner.bytes.data())->Owner)) {
        case OwnerVerdict::Trusted: return {};
        case OwnerVerdict::ElevatedServer:
            return std::unexpected(Error{
                    "pipe is owned by Administrators: the server is running elevated and this process is not; run both elevated or both not elevated"});
        case OwnerVerdict::OtherOwner: break;
    }
    return std::unexpected(Error{"pipe owned by another user"});
}

}  // namespace dwso
