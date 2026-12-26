#include "base/file.h"

#include <share.h>
#include <stdio.h>

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <iterator>
#include <string>

#include "support/temp_dir.h"

namespace dwso {
namespace {

using std::string_literals::operator""s;

// A directory for a test with no other file in it.
std::filesystem::path japaneseDirectory(const testing::TempDir& temp) {
    const std::filesystem::path directory = temp.file(u8"設定フォルダー");
    std::filesystem::create_directory(directory);
    return directory;
}

auto entryCount(const std::filesystem::path& directory) {
    return std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator());
}

TEST_CASE("A file is written and then replaced, with its bytes unchanged") {
    const testing::TempDir temp;
    const std::filesystem::path directory = japaneseDirectory(temp);
    const std::filesystem::path path = directory / u8"待ち行列.json";

    REQUIRE(writeAtomic(path, "first\r\n\0\x1A"s));
    CHECK(readFile(path) == "first\r\n\0\x1A"s);
    REQUIRE(writeAtomic(path, "second"));
    CHECK(readFile(path) == "second");
    REQUIRE(writeAtomic(path, ""));
    CHECK(readFile(path) == "");
    CHECK(entryCount(directory) == 1);

    const std::string large(100'000, 'x');
    REQUIRE(writeAtomic(path, large));
    CHECK(readFile(path) == large);
}

TEST_CASE("A target that is a directory is an error and leaves no temporary file") {
    const testing::TempDir temp;
    const std::filesystem::path directory = japaneseDirectory(temp);
    std::filesystem::create_directory(directory / "target");

    const auto result = writeAtomic(directory / "target", "data");
    REQUIRE_FALSE(result);
    CHECK(result.error().message.starts_with("write " + pathText(directory / "target") + ": "));
    CHECK(result.error().message.ends_with("(os error 5)"));
    CHECK(entryCount(directory) == 1);
}

TEST_CASE("A directory that does not exist is not created") {
    const testing::TempDir temp;
    CHECK_FALSE(writeAtomic(temp.file(u8"missing") / "file", "data"));
    CHECK_FALSE(std::filesystem::exists(temp.file(u8"missing")));
}

TEST_CASE("The old content stays while another handle without sharing holds the file") {
    const testing::TempDir temp;
    const std::filesystem::path directory = japaneseDirectory(temp);
    const std::filesystem::path path = directory / "file";
    REQUIRE(writeAtomic(path, "old"));

    FILE* holder = _wfsopen(path.c_str(), L"rb", _SH_DENYRW);
    REQUIRE(holder != nullptr);
    const auto result = writeAtomic(path, "new");
    fclose(holder);

    REQUIRE_FALSE(result);
    CHECK(result.error().message.ends_with(": permission denied (os error 5)"));
    CHECK(readFile(path) == "old");
    CHECK(entryCount(directory) == 1);
}

TEST_CASE("Reading tells a missing file from a directory") {
    const testing::TempDir temp;

    const auto missing = readFile(temp.file(u8"missing"));
    REQUIRE_FALSE(missing);
    CHECK(missing.error().not_found);
    CHECK(missing.error().message ==
          "read " + pathText(temp.file(u8"missing")) + ": no such file or directory (os error 2)");

    const auto below_missing = readFile(temp.file(u8"missing") / "file");
    REQUIRE_FALSE(below_missing);
    CHECK(below_missing.error().not_found);

    const auto directory = readFile(temp.path());
    REQUIRE_FALSE(directory);
    CHECK_FALSE(directory.error().not_found);
    CHECK(directory.error().message.ends_with(": permission denied (os error 5)"));
}

TEST_CASE("A path is shown as UTF-8, with an unpaired surrogate replaced") {
    CHECK(pathText(std::filesystem::path(u8"日本")) == "日本");
    CHECK(pathText(std::filesystem::path(std::wstring(1, static_cast<wchar_t>(0xD800)))) == "\uFFFD");
}

}  // namespace
}  // namespace dwso
