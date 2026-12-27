#include "base/paths.h"

#include <catch2/catch_test_macros.hpp>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "base/file.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

namespace fs = std::filesystem;

// The path of the chosen directory, character by character: comparing paths would not tell spellings apart.
std::wstring resolved(const ConfigDirLookup& lookup) {
    const auto dir = resolveConfigDir(lookup);
    INFO((dir ? std::string() : dir.error().message));
    REQUIRE(dir);
    CHECK(fs::is_directory(dir->path()));
    return dir->path().native();
}

std::wstring cleaned(const std::wstring& path) {
    const auto result = cleanAbsolutePath(path);
    REQUIRE(result);
    return result->native();
}

TEST_CASE("The override is used and created") {
    const testing::TempDir temp;
    const fs::path wanted = temp.path() / "new" / "cfg";
    CHECK(resolved({.override_dir = wanted}) == wanted.native());
}

TEST_CASE("The override comes before the environment") {
    const testing::TempDir temp;
    const fs::path environment = temp.path() / "env";
    fs::create_directory(environment);
    const fs::path wanted = temp.path() / "flag";
    CHECK(resolved({.override_dir = wanted, .environment = environment}) == wanted.native());
}

TEST_CASE("The directory of the environment is used only when it exists") {
    const testing::TempDir temp;
    const fs::path home = temp.path() / "home";
    const fs::path missing = temp.path() / "missing";
    const ConfigDirLookup lookup{.environment = missing, .home = home};
    CHECK(resolved(lookup) == (home / ".config" / "dwso").native());
    CHECK_FALSE(fs::exists(missing));

    fs::create_directory(missing);
    CHECK(resolved(lookup) == missing.native());
}

TEST_CASE("An empty value of the environment or a file is ignored") {
    const testing::TempDir temp;
    const fs::path file = temp.path() / "file";
    std::ofstream(file) << "x";
    const std::wstring expected = (temp.path() / ".config" / "dwso").native();
    CHECK(resolved({.environment = fs::path(), .home = temp.path()}) == expected);
    CHECK(resolved({.environment = file, .home = temp.path()}) == expected);
}

TEST_CASE("The directory beside the program comes before those of the user") {
    const testing::TempDir temp;
    const fs::path program = temp.path() / "bin" / "dwso.exe";
    const fs::path portable = temp.path() / "bin" / "config";
    const fs::path home = temp.path() / "home";
    const fs::path user = temp.path() / "user";
    fs::create_directories(portable);
    fs::create_directories(home / ".config" / "dwso");
    fs::create_directories(user / "dwso");
    CHECK(resolved({.program = program, .home = home, .user_config = user}) == portable.native());
}

TEST_CASE(".config in the home comes before the user's configuration directory") {
    const testing::TempDir temp;
    const fs::path home = temp.path() / "home";
    const fs::path user = temp.path() / "user";
    fs::create_directories(home / ".config" / "dwso");
    fs::create_directories(user / "dwso");
    CHECK(resolved({.program = temp.path() / "bin" / "dwso.exe", .home = home, .user_config = user}) ==
          (home / ".config" / "dwso").native());
}

TEST_CASE("The user's configuration directory is used when the home has none") {
    const testing::TempDir temp;
    const fs::path home = temp.path() / "home";
    const fs::path user = temp.path() / "user";
    fs::create_directories(user / "dwso");
    CHECK(resolved({.home = home, .user_config = user}) == (user / "dwso").native());
    CHECK_FALSE(fs::exists(home));
}

TEST_CASE(".config in the home is created when there is no directory") {
    const testing::TempDir temp;
    const fs::path home = temp.path() / "home";
    const fs::path user = temp.path() / "user";
    CHECK(resolved({.program = temp.path() / "bin" / "dwso.exe", .home = home, .user_config = user}) ==
          (home / ".config" / "dwso").native());
    CHECK_FALSE(fs::exists(user));
}

TEST_CASE("Without a home and without a directory there is an error") {
    const testing::TempDir temp;
    CHECK_FALSE(resolveConfigDir({}));
    CHECK_FALSE(resolveConfigDir({.user_config = temp.path() / "user"}));
}

TEST_CASE("An empty override and a directory that cannot be created are errors") {
    const testing::TempDir temp;
    CHECK_FALSE(resolveConfigDir({.override_dir = fs::path()}));

    const fs::path file = temp.path() / "file";
    std::ofstream(file) << "x";
    const auto dir = resolveConfigDir({.override_dir = file});
    REQUIRE_FALSE(dir);
    CHECK(dir.error().message.starts_with("create config directory " + pathText(file) + ": "));
}

TEST_CASE("A config directory with a long path is created and found") {
    const testing::TempDir temp;
    const fs::path top = temp.path() / u8"設定";
    const fs::path deep = top / std::wstring(100, L'x') / std::wstring(100, L'y') / std::wstring(100, L'z');
    REQUIRE(deep.native().size() > 300);
    // TempDir cannot remove paths of this length.
    struct Remove {
        std::wstring path;
        ~Remove() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } const remove{LR"(\\?\)" + top.native()};

    const auto created = resolveConfigDir({.override_dir = deep});
    REQUIRE(created);
    CHECK(created->path().native() == deep.native());
    CHECK(fs::is_directory(LR"(\\?\)" + deep.native()));
    // Found, not created: the home has no directory of its own.
    const auto found = resolveConfigDir({.environment = deep, .home = temp.path() / "home"});
    REQUIRE(found);
    CHECK(found->path().native() == deep.native());
    CHECK_FALSE(fs::exists(temp.path() / "home"));
}

TEST_CASE("Paths are compared by their parts") {
    const auto same = [](const std::wstring& left, const std::wstring& right) {
        return samePath(fs::path(left), fs::path(right)) && samePath(fs::path(right), fs::path(left));
    };
    const std::wstring drive = fs::temp_directory_path().root_name().native();  // a letter and its colon
    REQUIRE(drive.size() == 2);
    const std::wstring lower{static_cast<wchar_t>(std::towlower(drive[0])), L':'};
    const std::wstring upper{static_cast<wchar_t>(std::towupper(drive[0])), L':'};
    const std::wstring other{upper[0] == L'Z' ? L'Y' : L'Z', L':'};
    const std::wstring path = upper + L"\\a\\b";

    CHECK(same(path, upper + L"/a/b"));
    CHECK(same(path, upper + L"\\a\\b\\"));
    CHECK(same(path, upper + L"\\a\\\\.\\b\\."));
    CHECK(same(path, lower + L"\\a\\b"));
    CHECK(same(LR"(\\server\share\a)", L"//server/share/a/"));
    CHECK(same(L"a/b", L"a/./b"));
    CHECK(same(L"", L""));
    CHECK_FALSE(same(path, upper + L"\\a\\B"));
    CHECK_FALSE(same(path, upper + L"\\a"));
    CHECK_FALSE(same(path, other + L"\\a\\b"));
    CHECK_FALSE(same(upper + L"\\a", upper + L"a"));
    CHECK_FALSE(same(upper + L"\\a", L"\\a"));
    CHECK_FALSE(same(L"\\a", L"a"));
    CHECK_FALSE(same(upper + L"\\a\\x\\..", upper + L"\\a"));
    CHECK_FALSE(same(L"./a", L"a"));
    CHECK_FALSE(same(L"", L"."));
}

TEST_CASE("The files are in the config directory") {
    const testing::TempDir temp;
    const auto dir = resolveConfigDir({.override_dir = temp.path()});
    REQUIRE(dir);
    CHECK(dir->configFile().native() == (temp.path() / "config.toml").native());
    CHECK(dir->queueFile().native() == (temp.path() / "queue.json").native());
    CHECK(dir->logsDir().native() == (temp.path() / "logs").native());
}

TEST_CASE(".. and trailing separators are removed from a path, with and without \\\\?\\") {
    const testing::TempDir temp;
    const std::wstring base = temp.path().native();
    CHECK(resolved({.override_dir = base + L"\\a\\..\\.\\b\\\\"}) == base + L"\\b");
    CHECK_FALSE(fs::exists(temp.path() / "a"));

    const std::wstring verbatim = L"\\\\?\\" + base;
    CHECK(resolved({.override_dir = verbatim + L"\\c\\..\\.\\d\\"}) == verbatim + L"\\d");
    CHECK_FALSE(fs::exists(temp.path() / "c"));
    CHECK(resolved({.override_dir = verbatim + L"\\nested\\deeper"}) == verbatim + L"\\nested\\deeper");
    // `/` is not a separator after `\\?\`.
    CHECK(cleaned(verbatim + L"\\e/f\\") == verbatim + L"\\e/f");
}

TEST_CASE(".. does not remove the drive, and the root keeps its separator") {
    const testing::TempDir temp;
    const std::wstring root = temp.path().root_path().native();  // the drive and its `\`
    CHECK(cleaned(root) == root);
    CHECK(cleaned(root + L"..\\..") == root);
    CHECK(cleaned(L"\\\\?\\" + root + L"..\\..") == L"\\\\?\\" + root);
}

// Only the text is checked, without a server.
TEST_CASE(".. does not remove the share") {
    CHECK(cleaned(LR"(\\server\share)") == LR"(\\server\share\)");
    CHECK(cleaned(LR"(\\server\share\..\..)") == LR"(\\server\share\)");
    CHECK(cleaned(LR"(\\server\share\a\b\..)") == LR"(\\server\share\a)");
    CHECK(cleaned(L"//server/share/a/") == LR"(\\server\share\a)");
    CHECK(cleaned(LR"(\\?\UNC\server\share)") == LR"(\\?\UNC\server\share)");
    CHECK(cleaned(LR"(\\?\UNC\server\share\a\..\..\..)") == LR"(\\?\UNC\server\share\)");
}

}  // namespace
}  // namespace dwso
