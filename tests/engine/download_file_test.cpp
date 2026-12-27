#include "engine/download_file.h"

#include <windows.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "base/file.h"
#include "base/time.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

namespace fs = std::filesystem;

const Timestamp kNow = Timestamp(std::chrono::milliseconds(1768053096643));

// A directory with a Japanese name, either directly in the temporary directory or so far below it that only paths
// which begin with `\\?\` work with Windows.
class Directory {
public:
    explicit Directory(bool deep) : top_(temp_.file(u8"日本")), path_(top_) {
        if (deep) path_ = path_ / std::wstring(100, L'x') / std::wstring(100, L'y') / std::wstring(100, L'z');
        REQUIRE(createDirectories(path_));
    }
    // TempDir cannot remove paths of this length.
    ~Directory() {
        std::error_code ignored;
        fs::remove_all(LR"(\\?\)" + top_.native(), ignored);
    }
    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;

    const fs::path& path() const { return path_; }

private:
    testing::TempDir temp_;
    fs::path top_;
    fs::path path_;
};

std::vector<std::string> names(const fs::path& directory) {
    std::vector<std::string> found;
    for (const auto& entry : fs::directory_iterator(LR"(\\?\)" + directory.native())) {
        found.push_back(pathText(entry.path().filename()));
    }
    std::ranges::sort(found);
    return found;
}

void put(const fs::path& path, std::string_view content) { REQUIRE(writeAtomic(path, content)); }

std::string content(const fs::path& path) {
    const auto read = readFile(path);
    return read ? *read : "(" + read.error().message + ")";
}

std::string settled(const fs::path& directory, std::string_view name) {
    const auto result = settleName(directory, name, kNow);
    INFO((result ? std::string() : result.error().message));
    REQUIRE(result);
    return *result;
}

TEST_CASE("A name is taken with an empty file, and a taken one gets the time and a number") {
    const Directory directory(GENERATE(false, true));
    const fs::path& path = directory.path();

    CHECK(settled(path, "a.txt") == "a.txt");
    CHECK(content(path / "a.txt") == "");
    CHECK(settled(path, "a.txt") == "a[1768053096643].txt");
    CHECK(settled(path, "a.txt") == "a[1768053096643](1).txt");
    CHECK(settled(path, "a.txt") == "a[1768053096643](2).txt");
    CHECK(names(path).size() == 4);
}

TEST_CASE("A reserved name is left out, compared without case, although no file has it") {
    const Directory directory(false);
    const std::vector<std::string> reserved{"A.TXT", "a[1768053096643].txt"};

    const auto name = settleName(directory.path(), "a.txt", kNow, reserved);

    REQUIRE(name);
    CHECK(*name == "a[1768053096643](1).txt");
    CHECK(names(directory.path()) == std::vector<std::string>{*name});
}

TEST_CASE("A file and a directory that have the name are left alone") {
    const Directory directory(GENERATE(false, true));
    const fs::path& path = directory.path();
    put(path / "a.txt", "of the user");
    put(path / "a[1768053096643].txt", "also of the user");
    REQUIRE(createDirectories(path / "a[1768053096643](1).txt"));
    put(path / "a[1768053096643](1).txt" / "inside", "kept");

    CHECK(settled(path, "a.txt") == "a[1768053096643](2).txt");
    CHECK(content(path / "a.txt") == "of the user");
    CHECK(content(path / "a[1768053096643].txt") == "also of the user");
    CHECK(content(path / "a[1768053096643](1).txt" / "inside") == "kept");
    // Another spelling of the case is the same name on Windows.
    CHECK(settled(path, "A.TXT") != "A.TXT");
    CHECK(content(path / "a.txt") == "of the user");
}

TEST_CASE("Missing directories are created") {
    const Directory directory(GENERATE(false, true));
    const fs::path path = directory.path() / u8"新しい" / "below";
    CHECK(settled(path, "a.txt") == "a.txt");
    CHECK(content(path / "a.txt") == "");
}

TEST_CASE("A name of 255 units that is taken gets a name that can be created") {
    const Directory directory(GENERATE(false, true));
    const std::string name = std::string(251, 'a') + ".txt";
    CHECK(settled(directory.path(), name) == name);
    const std::string next = settled(directory.path(), name);
    CHECK(next == std::string(236, 'a') + "[1768053096643].txt");
    CHECK(fileSize(directory.path() / next) == 0);
}

TEST_CASE("A name that could leave the directory or name something else is refused") {
    const Directory directory(GENERATE(false, true));
    const fs::path path = directory.path() / "inner";
    REQUIRE(createDirectories(path));
    put(path / "a.txt", "of the user");

    // A name with a drive, that of the test directory, names another place.
    const std::string drive = pathText(path.root_name());
    const std::string rooted = drive + "\\b";
    const std::string relative = drive + "b";
    const std::vector<std::string_view> names_to_refuse = {"",
                                                           ".",
                                                           "..",
                                                           "../b",
                                                           "..\\b",
                                                           "b/c",
                                                           "b\\c",
                                                           rooted,
                                                           relative,
                                                           "a.txt:stream",
                                                           "a.txt::$DATA",
                                                           "NUL",
                                                           "con.txt",
                                                           "b.",
                                                           "b ",
                                                           "a.txt.",
                                                           "a.txt ",
                                                           "b\n",
                                                           std::string_view("a.txt\0b", 7)};
    for (const std::string_view name : names_to_refuse) {
        INFO("name: " << name);
        CHECK_FALSE(settleName(path, name, kNow));
    }
    CHECK(names(path) == std::vector<std::string>{"a.txt"});
    CHECK(names(directory.path()) == std::vector<std::string>{"inner"});
    CHECK(content(path / "a.txt") == "of the user");
    // No stream was added either.
    WIN32_FIND_STREAM_DATA stream{};
    const HANDLE streams =
            FindFirstStreamW((LR"(\\?\)" + (path / "a.txt").native()).c_str(), FindStreamInfoStandard, &stream, 0);
    REQUIRE(streams != INVALID_HANDLE_VALUE);
    CHECK_FALSE(FindNextStreamW(streams, &stream));
    FindClose(streams);
}

TEST_CASE("A directory that cannot be used is an error") {
    const Directory directory(false);
    put(directory.path() / "file", "kept");

    const auto below_file = settleName(directory.path() / "file", "a.txt", kNow);
    REQUIRE_FALSE(below_file);
    CHECK(below_file.error().message.starts_with("create directory " + pathText(directory.path() / "file") + ": "));
    CHECK(content(directory.path() / "file") == "kept");

    const std::wstring cut = (directory.path() / "cut").native() + std::wstring(1, L'\0') + L"rest";
    CHECK_FALSE(settleName(fs::path(cut), "a.txt", kNow));
    CHECK(names(directory.path()) == std::vector<std::string>{"file"});
}

TEST_CASE("Only an empty file is removed") {
    const Directory directory(GENERATE(false, true));
    const fs::path& path = directory.path();
    put(path / "empty", "");
    put(path / "one", "x");
    REQUIRE(createDirectories(path / "folder"));

    CHECK(removeIfEmpty(path / "empty") == true);
    CHECK(removeIfEmpty(path / "one") == false);
    CHECK(removeIfEmpty(path / "folder") == false);
    CHECK(removeIfEmpty(path / "missing") == false);
    CHECK(names(path) == std::vector<std::string>{"folder", "one"});
    CHECK(content(path / "one") == "x");
}

std::expected<fs::path, Error> move(const fs::path& file, std::string_view target,
                                    const std::vector<std::string>& reserved = {}) {
    const auto directory = moveTarget(file, target);
    if (!directory) return std::unexpected(directory.error());
    return moveIntoDirectory(file, *directory, kNow, reserved);
}

TEST_CASE("A finished file gets a name that is free") {
    const Directory directory(false);
    const fs::path file = directory.path() / "a.txt";
    put(file, "content");

    const auto renamed = renameDownload(file, "日本.txt", kNow, {});

    REQUIRE(renamed);
    CHECK(renamed->native() == (directory.path() / u8"日本.txt").native());
    CHECK(names(directory.path()) == std::vector<std::string>{"日本.txt"});
    CHECK(content(*renamed) == "content");
}

TEST_CASE("A finished file whose new name is taken gets another one, and the other file is left alone") {
    const Directory directory(false);
    put(directory.path() / "a.txt", "content");
    put(directory.path() / "b.txt", "of the user");

    const auto renamed = renameDownload(directory.path() / "a.txt", "b.txt", kNow, {});

    REQUIRE(renamed);
    CHECK(renamed->filename() == "b[1768053096643].txt");
    CHECK(content(*renamed) == "content");
    CHECK(content(directory.path() / "b.txt") == "of the user");
    CHECK(names(directory.path()).size() == 2);
}

TEST_CASE("A finished file does not get a name that another download holds without a file") {
    const Directory directory(false);
    put(directory.path() / "a.txt", "content");
    const std::vector<std::string> reserved{"B.TXT"};

    const auto renamed = renameDownload(directory.path() / "a.txt", "b.txt", kNow, reserved);

    REQUIRE(renamed);
    CHECK(renamed->filename() == "b[1768053096643].txt");
}

TEST_CASE("A new name that the finished file has already changes nothing") {
    const Directory directory(false);
    put(directory.path() / "a.txt", "content");

    const auto renamed = renameDownload(directory.path() / "a.txt", "a.txt", kNow, {});

    REQUIRE(renamed);
    CHECK(renamed->native() == (directory.path() / "a.txt").native());
    CHECK(names(directory.path()) == std::vector<std::string>{"a.txt"});
}

TEST_CASE("A new name that differs only in case is given to the finished file") {
    const Directory directory(false);
    put(directory.path() / "a.txt", "content");

    const auto renamed = renameDownload(directory.path() / "a.txt", "A.txt", kNow, {});

    REQUIRE(renamed);
    CHECK(renamed->filename() == "A.txt");
    CHECK(names(directory.path()) == std::vector<std::string>{"A.txt"});
    CHECK(content(*renamed) == "content");
}

TEST_CASE("A new name that would leave the directory is refused") {
    const Directory directory(false);
    put(directory.path() / "a.txt", "content");

    CHECK_FALSE(renameDownload(directory.path() / "a.txt", "..\\b.txt", kNow, {}));
    CHECK(names(directory.path()) == std::vector<std::string>{"a.txt"});
}

TEST_CASE("A file is moved into a new directory, given as an absolute or a relative path") {
    const Directory directory(GENERATE(false, true));
    const fs::path source = directory.path() / "src";
    REQUIRE(createDirectories(source));

    const fs::path absolute = directory.path() / "x" / "y" / "z";
    put(source / "a.txt", "hello");
    const auto moved = move(source / "a.txt", pathText(absolute));
    REQUIRE(moved);
    CHECK(moved->native() == (absolute / "a.txt").native());
    CHECK(content(absolute / "a.txt") == "hello");
    CHECK(names(source).empty());

    put(source / "a.txt", "again");
    const auto relative = move(source / "a.txt", "./images/sub/");
    REQUIRE(relative);
    CHECK(relative->native() == (source / "images" / "sub" / "a.txt").native());
    CHECK(content(*relative) == "again");
    CHECK(names(source) == std::vector<std::string>{"images"});
}

TEST_CASE("A target with .. and an empty target are refused") {
    const Directory directory(false);
    const fs::path source = directory.path() / "src";
    REQUIRE(createDirectories(source));
    put(source / "a.txt", "hello");

    for (const std::string_view target : {"../x", "a/../b", "..", "a\\.."}) {
        const auto moved = move(source / "a.txt", target);
        REQUIRE_FALSE(moved);
        CHECK(moved.error().message == "contains '..'");
    }
    for (const std::string_view target : {"", "   "}) {
        const auto moved = move(source / "a.txt", target);
        REQUIRE_FALSE(moved);
        CHECK(moved.error().message == "empty path");
    }
    CHECK_FALSE(move(source / "a.txt", std::string_view("x\0y", 3)));
    CHECK(names(directory.path()) == std::vector<std::string>{"src"});
    CHECK(names(source) == std::vector<std::string>{"a.txt"});
}

TEST_CASE("A moved file does not replace a file of its name") {
    const Directory directory(GENERATE(false, true));
    const fs::path source = directory.path() / "src";
    const fs::path target = directory.path() / "dest";
    REQUIRE(createDirectories(source));
    REQUIRE(createDirectories(target));
    put(source / "a.txt", "new");
    put(target / "a.txt", "old");

    const auto moved = move(source / "a.txt", pathText(target));
    REQUIRE(moved);
    CHECK(moved->filename() != "a.txt");
    CHECK(moved->parent_path().native() == target.native());
    CHECK(content(target / "a.txt") == "old");
    CHECK(content(*moved) == "new");
    CHECK(names(source).empty());
}

TEST_CASE("A moved file does not get a name that another download holds in the target") {
    const Directory directory(false);
    put(directory.path() / "a.txt", "content");

    const auto moved = move(directory.path() / "a.txt", "sub", {"A.TXT"});

    REQUIRE(moved);
    CHECK(moved->filename() == "a[1768053096643].txt");
    CHECK(content(*moved) == "content");
}

TEST_CASE("A link that leads nowhere at the target of a move is left alone, and nothing is written where it points") {
    const Directory directory(false);
    const fs::path target = directory.path() / "dest";
    REQUIRE(createDirectories(target));
    put(directory.path() / "a.txt", "content");
    if (!CreateSymbolicLinkW((target / "a.txt").c_str(), (directory.path() / "elsewhere").c_str(),
                             SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        SKIP("symbolic links cannot be created");
    }

    const auto moved = move(directory.path() / "a.txt", "dest");

    REQUIRE(moved);
    CHECK(moved->filename() == "a[1768053096643].txt");
    CHECK(names(directory.path()) == std::vector<std::string>{"dest"});
}

TEST_CASE("A move into the directory of the file does nothing") {
    const Directory directory(GENERATE(false, true));
    const fs::path file = directory.path() / "a.txt";
    put(file, "hello");

    for (const std::string& target :
         {std::string("."), std::string("./"), pathText(directory.path()), pathText(directory.path()) + "/"}) {
        const auto moved = move(file, target);
        REQUIRE(moved);
        CHECK(moved->native() == file.native());
    }
    CHECK(names(directory.path()) == std::vector<std::string>{"a.txt"});
    CHECK(content(file) == "hello");
}

TEST_CASE("A directory or a missing file is not moved") {
    const Directory directory(false);
    REQUIRE(createDirectories(directory.path() / "folder"));

    CHECK_FALSE(move(directory.path() / "folder", "target"));
    CHECK_FALSE(move(directory.path() / "missing", "target"));
    CHECK_FALSE(isDirectory(directory.path() / "target"));
    CHECK(isDirectory(directory.path() / "folder"));
}

TEST_CASE("A copy and delete keeps the modified time and replaces nothing") {
    const Directory directory(GENERATE(false, true));
    const fs::path source = directory.path() / "src.bin";
    const fs::path target = directory.path() / "dst.bin";
    put(source, "data");
    REQUIRE(setModifiedTime(source, *parseTimestamp("2001-02-03T04:05:06Z")));
    put(directory.path() / "other", "kept");

    CHECK_FALSE(copyThenRemove(source, directory.path() / "other"));
    CHECK(content(source) == "data");
    CHECK(content(directory.path() / "other") == "kept");

    REQUIRE(copyThenRemove(source, target));
    CHECK(names(directory.path()) == std::vector<std::string>{"dst.bin", "other"});
    CHECK(content(target) == "data");
    WIN32_FILE_ATTRIBUTE_DATA data{};
    REQUIRE(GetFileAttributesExW((LR"(\\?\)" + target.native()).c_str(), GetFileExInfoStandard, &data));
    const uint64_t ticks = (uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32) | data.ftLastWriteTime.dwLowDateTime;
    CHECK(ticks == (981'173'106 + 11'644'473'600ULL) * 10'000'000);
}

}  // namespace
}  // namespace dwso
