#include "platform/windows/folders.h"

#include <windows.h>

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>

#include "base/paths.h"

namespace dwso {
namespace {

// Only the fields are looked at. resolveConfigDir would find or create the config directory of the user.

TEST_CASE("A variable of the environment is read, also an empty and a long one") {
    constexpr const wchar_t* kName = L"DWSO_PLATFORM_TEST";
    REQUIRE(SetEnvironmentVariableW(kName, nullptr));
    CHECK_FALSE(environmentVariable(kName));
    REQUIRE(SetEnvironmentVariableW(kName, L""));
    CHECK(environmentVariable(kName) == L"");
    for (const size_t length : {size_t{1}, size_t{127}, size_t{128}, size_t{129}, size_t{5000}}) {
        const std::wstring value(length, L'値');
        REQUIRE(SetEnvironmentVariableW(kName, value.c_str()));
        CHECK(environmentVariable(kName) == value);
    }
}

TEST_CASE("The path of the program and the folders of the user are found") {
    const auto program = programPath();
    REQUIRE(program);
    CHECK(program->filename() == "dwso_platform_tests.exe");
    CHECK(std::filesystem::is_regular_file(*program));
    const auto home = homeFolder();
    REQUIRE(home);
    CHECK(home->is_absolute());
    CHECK(std::filesystem::is_directory(*home));
    const auto user_config = userConfigFolder();
    REQUIRE(user_config);
    CHECK(user_config->is_absolute());
    CHECK(user_config != home);
    const auto downloads = downloadsFolder();
    REQUIRE(downloads);
    CHECK(downloads->is_absolute());
}

TEST_CASE("The lookup of the config directory starts from the environment and the folders of the process") {
    REQUIRE(SetEnvironmentVariableW(L"DWSO_CONFIG_DIR", L"from the environment"));
    const ConfigDirLookup lookup = processConfigDirLookup();
    CHECK_FALSE(lookup.override_dir);
    CHECK(lookup.environment == std::filesystem::path(L"from the environment"));
    CHECK(lookup.program == programPath());
    CHECK(lookup.home == homeFolder());
    CHECK(lookup.user_config == userConfigFolder());

    REQUIRE(SetEnvironmentVariableW(L"DWSO_CONFIG_DIR", nullptr));
    const ConfigDirLookup without = processConfigDirLookup("given");
    CHECK(without.override_dir == std::filesystem::path("given"));
    CHECK_FALSE(without.environment);
}

}  // namespace
}  // namespace dwso
