#include "model/pipe_name.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

#include "base/file.h"
#include "base/lowercase.h"
#include "base/paths.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

namespace fs = std::filesystem;

// Puts the working directory back, so that the temporary directory can be removed.
class WorkingDirectory {
public:
    explicit WorkingDirectory(const fs::path& path) : previous_(fs::current_path()) { fs::current_path(path); }
    ~WorkingDirectory() { fs::current_path(previous_); }
    WorkingDirectory(const WorkingDirectory&) = delete;
    WorkingDirectory& operator=(const WorkingDirectory&) = delete;

private:
    fs::path previous_;
};

std::string nameOf(const fs::path& directory) {
    const auto dir = resolveConfigDir({.override_dir = directory});
    REQUIRE(dir);
    const auto name = pipeName(*dir, std::nullopt);
    REQUIRE(name);
    return *name;
}

TEST_CASE("FNV-1a gives the values of its definition") {
    CHECK(fnv1a64("") == 0xcbf29ce484222325);
    CHECK(fnv1a64("a") == 0xaf63dc4c8601ec8c);
    CHECK(fnv1a64("foobar") == 0x85944171f73967e8);
}

TEST_CASE("The pipe name is the hash of the lower-cased directory") {
    const testing::TempDir temp;
    const fs::path directory = temp.file(u8"Config");
    CHECK(nameOf(directory) == std::format(R"(\\.\pipe\dwso-{:016x})", fnv1a64(toLowercase(pathText(directory)))));
}

TEST_CASE("Every spelling of a directory gives the same pipe name") {
    const testing::TempDir temp;
    const fs::path directory = temp.file(u8"Config-äöü");
    const std::string name = nameOf(directory);
    const std::wstring text = directory.native();

    CHECK(nameOf(temp.file(u8"CONFIG-ÄÖÜ")) == name);
    CHECK(nameOf(temp.file(u8"config-äöü")) == name);
    std::wstring slashes = text;
    for (wchar_t& c : slashes) {
        if (c == L'\\') c = L'/';
    }
    CHECK(nameOf(slashes) == name);
    CHECK(nameOf(text + L"\\") == name);
    CHECK(nameOf(text + L"//\\") == name);
    CHECK(nameOf(text + L"\\sub\\..") == name);
    // Windows drops the space of this spelling only when no separator follows it.
    CHECK(nameOf(text + L" .\\") == name);
    {
        const WorkingDirectory inside(temp.path());
        CHECK(nameOf(u8"Config-äöü") == name);
        CHECK(nameOf(u8".\\Config-äöü\\") == name);
    }

    CHECK(nameOf(temp.file(u8"Other")) != name);
}

TEST_CASE("A valid override is the pipe name, an invalid one is an error") {
    const testing::TempDir temp;
    const auto dir = resolveConfigDir({.override_dir = temp.path()});
    REQUIRE(dir);

    CHECK(pipeName(*dir, R"(\\.\pipe\dwso-pinned)") == R"(\\.\pipe\dwso-pinned)");
    CHECK(pipeName(*dir, "") == nameOf(temp.path()));
    for (const std::string_view invalid : {"//./pipe/dwso-x", "foo", R"(\\.\pipe\a\b)"}) {
        const auto name = pipeName(*dir, invalid);
        REQUIRE_FALSE(name);
        CHECK(name.error().message.starts_with("DWSO_PIPE: "));
    }
}

TEST_CASE("Pipe names are accepted and refused") {
    const std::string space = R"(\\.\pipe\)";
    const std::size_t limit = 256 - space.size();
    for (const std::string& name : {std::string(R"(\\.\pipe\dwso-0123456789abcdef)"), std::string(R"(\\.\PIPE\x)"),
                                    space + std::string(limit, 'a')}) {
        INFO(name);
        CHECK(validatePipeName(name));
    }
    for (const std::string& name :
         {std::string(), std::string("foo"), space, std::string(R"(\\.\pipe\a\b)"), std::string("//./pipe/dwso-x"),
          space + std::string(300, 'a'), space + std::string(limit + 1, 'a'),
          // A character above U+FFFF counts as two UTF-16 units.
          space + std::string(limit - 1, 'a') + "😀"}) {
        INFO(name);
        CHECK_FALSE(validatePipeName(name));
    }
}

TEST_CASE("The errors of a pipe name say what is wrong") {
    const auto error = [](std::string_view name) {
        const auto result = validatePipeName(name);
        REQUIRE_FALSE(result);
        return result.error().message;
    };
    CHECK(error(R"(a\"b)") == R"(must start with \\.\pipe\ (case-insensitive), got "a\\\"b")");
    CHECK(error(R"(\\.\pipe\)") == "pipe name is empty after the prefix");
    CHECK(error(R"(\\.\pipe\a\b)") == R"(pipe name must not contain \ after the prefix, got "\\\\.\\pipe\\a\\b")");
    CHECK(error(std::string(R"(\\.\pipe\)") + std::string(248, 'a')) ==
          "pipe name is 257 UTF-16 units long, exceeds the limit of 256");
}

}  // namespace
}  // namespace dwso
