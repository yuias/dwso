#include "script/files.h"

#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "support/temp_dir.h"

namespace dwso {
namespace {

using Names = std::vector<std::filesystem::path>;

void write(const std::filesystem::path& path, std::string_view text) { std::ofstream(path, std::ios::binary) << text; }

TEST_CASE("The scripts of a directory are its files with the extension js, in the order of their bytes") {
    const testing::TempDir temp;
    for (const char8_t* name : {u8"c.js", u8"a.js", u8"readme.txt", u8"config.json", u8"noext", u8"b.js", u8"D.js",
                                u8"upper.JS", u8"日本.js"}) {
        write(temp.file(name), "");
    }

    const auto names = scriptFiles(temp.path());

    REQUIRE(names);
    CHECK(*names == Names{"D.js", "a.js", "b.js", "c.js", u8"日本.js"});
}

TEST_CASE("Directories are no scripts, also one that is named like one, and their files are not looked at") {
    const testing::TempDir temp;
    write(temp.file(u8"script.js"), "");
    std::filesystem::create_directory(temp.file(u8"sub"));
    write(temp.file(u8"sub") / "nested.js", "");
    std::filesystem::create_directory(temp.file(u8"dir.js"));

    const auto names = scriptFiles(temp.path());

    REQUIRE(names);
    CHECK(*names == Names{"script.js"});
}

TEST_CASE("A link to a file is no script") {
    const testing::TempDir temp;
    const testing::TempDir outside;
    write(outside.file(u8"outside.js"), "");
    write(temp.file(u8"real.js"), "");
    std::error_code error;
    std::filesystem::create_symlink(outside.file(u8"outside.js"), temp.file(u8"link.js"), error);
    if (error) SKIP("symbolic links cannot be created");

    const auto names = scriptFiles(temp.path());

    REQUIRE(names);
    CHECK(*names == Names{"real.js"});
}

TEST_CASE("A missing scripts directory is created and has no scripts") {
    const testing::TempDir temp;
    const std::filesystem::path directory = temp.file(u8"config") / "scripts";

    const auto names = scriptFiles(directory);

    REQUIRE(names);
    CHECK(names->empty());
    CHECK(std::filesystem::is_directory(directory));
}

TEST_CASE("A list of the scripts creates no directory") {
    const testing::TempDir temp;

    CHECK(scanScriptFiles(temp.file(u8"scripts")).empty());

    CHECK_FALSE(std::filesystem::exists(temp.file(u8"scripts")));
}

TEST_CASE("A file in the place of the scripts directory is an invalid directory") {
    const testing::TempDir temp;
    write(temp.file(u8"scripts"), "");

    const auto names = scriptFiles(temp.file(u8"scripts"));

    REQUIRE_FALSE(names);
    CHECK(names.error().message.starts_with("Invalid script directory: "));
    CHECK(names.error().message.ends_with("scripts"));
}

TEST_CASE("A script of more than 1 MiB is refused") {
    const testing::TempDir temp;
    write(temp.file(u8"a.js"), std::string(1024 * 1024 + 1, ' '));

    const auto text = readScript(temp.file(u8"a.js"));

    REQUIRE_FALSE(text);
    CHECK(text.error().message == "Script exceeds the 1048576 byte size limit (1048577 bytes)");
}

TEST_CASE("A script that is not UTF-8 is refused") {
    const testing::TempDir temp;
    write(temp.file(u8"a.js"), "// \x82\xA0");

    const auto text = readScript(temp.file(u8"a.js"));

    REQUIRE_FALSE(text);
    CHECK(text.error().message == "Script is not UTF-8");
}

}  // namespace
}  // namespace dwso
