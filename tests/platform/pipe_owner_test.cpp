#include "platform/windows/pipe_owner.h"

#include <windows.h>

#include <sddl.h>
#include <wil/resource.h>

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "base/utf.h"
#include "support/pipe_server.h"

namespace dwso {
namespace {

wil::unique_any_psid sid(const wchar_t* text) {
    wil::unique_any_psid result;
    REQUIRE(ConvertStringSidToSidW(text, result.put()));
    return result;
}

TEST_CASE("The owner of a pipe is trusted only when it is one of the own SIDs") {
    const auto user = sid(L"S-1-5-21-1-2-3-1001");
    const auto default_owner = sid(L"S-1-5-21-1-2-3-1002");
    const auto administrators = sid(L"S-1-5-32-544");
    const auto other = sid(L"S-1-5-21-1-2-3-1003");
    const auto decide = [&](PSID owner, PSID own_default_owner) {
        return decideOwner(owner, user.get(), own_default_owner);
    };

    CHECK(decide(user.get(), default_owner.get()) == OwnerVerdict::Trusted);
    CHECK(decide(default_owner.get(), default_owner.get()) == OwnerVerdict::Trusted);
    // An elevated token makes Administrators the default owner, so a pipe that it created is its own.
    CHECK(decide(administrators.get(), administrators.get()) == OwnerVerdict::Trusted);

    CHECK(decide(administrators.get(), default_owner.get()) == OwnerVerdict::ElevatedServer);
    CHECK(decide(other.get(), default_owner.get()) == OwnerVerdict::OtherOwner);
    CHECK(decide(nullptr, default_owner.get()) == OwnerVerdict::OtherOwner);
}

TEST_CASE("A pipe of the own process passes the owner check") {
    const std::string name = testing::testPipeName();
    const testing::PipeServer server(name,
                                     [](testing::PipeServer::Connection& connection) { connection.waitForClose(); });
    const std::u16string wide = toUtf16(name);
    const wil::unique_hfile client(CreateFileW(std::wstring(wide.begin(), wide.end()).c_str(),
                                               GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr));
    REQUIRE(client);
    const auto checked = checkPipeOwner(client.get());
    INFO((checked ? "" : checked.error().message));
    CHECK(checked);
}

TEST_CASE("The owner check refuses what another account owns") {
    // Any object has an owner. The files of Windows belong to TrustedInstaller.
    std::array<wchar_t, MAX_PATH> directory{};
    REQUIRE(GetSystemDirectoryW(directory.data(), static_cast<UINT>(directory.size())) > 0);
    const std::wstring path = std::wstring(directory.data()) + L"\\kernel32.dll";
    const wil::unique_hfile file(CreateFileW(path.c_str(), GENERIC_READ,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    REQUIRE(file);
    const auto checked = checkPipeOwner(file.get());
    REQUIRE_FALSE(checked);
    CHECK(checked.error().message == "pipe owned by another user");
}

TEST_CASE("An owner check that cannot read the owner refuses") {
    // A handle that may not read the security descriptor.
    const std::string name = testing::testPipeName();
    const testing::PipeServer server(name,
                                     [](testing::PipeServer::Connection& connection) { connection.waitForClose(); });
    const std::u16string wide = toUtf16(name);
    const wil::unique_hfile client(CreateFileW(std::wstring(wide.begin(), wide.end()).c_str(), FILE_WRITE_DATA, 0,
                                               nullptr, OPEN_EXISTING, 0, nullptr));
    REQUIRE(client);
    const auto checked = checkPipeOwner(client.get());
    REQUIRE_FALSE(checked);
    CHECK(checked.error().message.starts_with("could not verify the pipe owner: "));
}

}  // namespace
}  // namespace dwso
