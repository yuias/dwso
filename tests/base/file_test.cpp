#include "base/file.h"

#include <windows.h>
#include <share.h>
#include <stdio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <iterator>
#include <latch>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "base/time.h"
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

TEST_CASE("A file is read from an offset on") {
    const testing::TempDir temp;
    const std::filesystem::path path = japaneseDirectory(temp) / u8"記録";
    REQUIRE(writeAtomic(path, "0123456789"));
    CHECK(readFile(path, 4) == "456789");
    CHECK(readFile(path, 10) == "");
    CHECK(readFile(path, 11) == "");
}

TEST_CASE("The files of a directory are listed without its directories") {
    const testing::TempDir temp;
    const std::filesystem::path directory = japaneseDirectory(temp);
    const auto names = [&directory] {
        auto found = fileNames(directory);
        REQUIRE(found);
        std::ranges::sort(*found);
        return *found;
    };
    CHECK(names().empty());
    REQUIRE(writeAtomic(directory / u8"記録", "x"));
    REQUIRE(writeAtomic(directory / "a", ""));
    std::filesystem::create_directory(directory / "b");
    CHECK(names() == std::vector<std::filesystem::path>{"a", u8"記録"});

    const auto missing = fileNames(directory / "missing");
    REQUIRE_FALSE(missing);
    CHECK(missing.error().not_found);
}

TEST_CASE("Data is added at the end of a file, which is created when it is missing") {
    const testing::TempDir temp;
    const std::filesystem::path path = japaneseDirectory(temp) / u8"記録";
    auto first = AppendFile::open(path);
    REQUIRE(first);
    REQUIRE(first->append("one\n"));
    auto second = AppendFile::open(path);
    REQUIRE(second);
    REQUIRE(second->append("two\n"));
    REQUIRE(first->append("three\n"));
    CHECK(readFile(path) == "one\ntwo\nthree\n");
    // Neither of them keeps others from deleting it.
    CHECK(removeFile(path));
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

TEST_CASE("A file is replaced while another handle that shares reading, writing and deleting holds it") {
    const testing::TempDir temp;
    const std::filesystem::path directory = japaneseDirectory(temp);
    const std::filesystem::path path = directory / "file";
    REQUIRE(writeAtomic(path, "old"));

    const HANDLE holder =
            CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(holder != INVALID_HANDLE_VALUE);
    const auto result = writeAtomic(path, "new");
    std::array<char, 16> buffer{};
    DWORD count = 0;
    const BOOL read = ReadFile(holder, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr);
    const auto now = readFile(path);
    const auto entries = entryCount(directory);
    CloseHandle(holder);

    INFO((result ? std::string() : result.error().message));
    CHECK(result);
    REQUIRE(read);
    CHECK(std::string(buffer.data(), count) == "old");
    CHECK(now == "new");
    CHECK(entries == 1);
}

// Windows may refuse one replacement in a few thousand, or miss the file for a moment, while a reader runs at full
// speed. So only a reader that stops the writer is a failure.
TEST_CASE("Reading a file does not stop a writer") {
    const testing::TempDir temp;
    const std::filesystem::path path = temp.file(u8"file");
    const std::string first(100'000, 'a');
    const std::string second(200'000, 'b');
    REQUIRE(writeAtomic(path, first));

    std::atomic<int> reads = 0;
    std::atomic<bool> done = false;
    std::string read_error;  // written by the reader, read after it has ended
    std::thread reader([&] {
        while (!done) {
            const auto content = readFile(path);
            if (!content) {
                if (!content.error().not_found) read_error = content.error().message;
            } else if (*content != first && *content != second) {
                read_error = "a content that was never written";
            }
            ++reads;
        }
    });
    while (reads == 0) std::this_thread::yield();

    constexpr int kWrites = 300;
    int failed_writes = 0;
    for (int i = 0; i < kWrites; ++i) {
        if (!writeAtomic(path, i % 2 == 0 ? second : first)) ++failed_writes;
    }
    done = true;
    reader.join();

    // A reader that does not share deletion makes most of the writes fail.
    CHECK(failed_writes < kWrites / 10);
    CHECK(read_error == "");
}

// The paths of this test are too long for the calls of Windows unless they begin with `\\?\`.
TEST_CASE("Files are written and read beyond the length of MAX_PATH") {
    const testing::TempDir temp;
    const std::wstring component(100, L'x');
    const std::filesystem::path top = temp.path() / component;
    const std::filesystem::path deep = top / component / component;
    const auto verbatim = [](const std::filesystem::path& path) { return LR"(\\?\)" + path.native(); };
    std::filesystem::create_directories(verbatim(deep));
    // TempDir cannot remove paths of this length.
    struct Remove {
        std::filesystem::path path;
        ~Remove() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } const remove{verbatim(top)};

    const std::filesystem::path path = deep / "file";
    REQUIRE(path.native().size() > 300);
    REQUIRE(writeAtomic(path, "old"));
    CHECK(readFile(path) == "old");

    // The second way of replacing the target takes the long path too.
    const HANDLE holder =
            CreateFileW(verbatim(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(holder != INVALID_HANDLE_VALUE);
    const auto result = writeAtomic(path, "new");
    CloseHandle(holder);
    CHECK(result);
    CHECK(readFile(path) == "new");

    const auto missing = readFile(deep / "missing");
    REQUIRE_FALSE(missing);
    CHECK(missing.error().not_found);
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

// The writer is late enough for the first attempt to miss the file. Under load it can also be too late for the last
// one, which proves nothing either way, so several trials are made.
TEST_CASE("A file that appears within the pause of the retries is read") {
    const testing::TempDir temp;
    constexpr int kTrials = 20;
    int read = 0;
    for (int trial = 0; trial < kTrials && read == 0; ++trial) {
        const std::filesystem::path path = temp.path() / std::to_string(trial);
        std::latch started(1);
        std::thread writer([&] {
            started.count_down();
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            CHECK(writeAtomic(path, "late"));
        });
        started.wait();
        const auto content = readFile(path);
        writer.join();
        if (content == "late") ++read;
    }
    CHECK(read > 0);
}

TEST_CASE("A file is created only where there is none") {
    const testing::TempDir temp;
    const std::filesystem::path directory = japaneseDirectory(temp);
    const std::filesystem::path path = directory / u8"設定.toml";

    CHECK(createAtomic(path, "first") == true);
    CHECK(readFile(path) == "first");
    CHECK(createAtomic(path, "second") == false);
    CHECK(readFile(path) == "first");
    CHECK(entryCount(directory) == 1);

    std::filesystem::create_directory(directory / "target");
    CHECK(createAtomic(directory / "target", "data") == false);
    CHECK(entryCount(directory) == 2);

    const auto result = createAtomic(directory / "missing" / "file", "data");
    REQUIRE_FALSE(result);
    CHECK(result.error().message.starts_with("write " + pathText(directory / "missing" / "file") + ": "));
}

TEST_CASE("Of two calls that create the same file at the same moment one succeeds") {
    const testing::TempDir temp;
    constexpr int kTrials = 50;
    for (int trial = 0; trial < kTrials; ++trial) {
        const std::filesystem::path directory = temp.path() / std::to_string(trial);
        std::filesystem::create_directory(directory);
        const std::filesystem::path path = directory / "file";

        std::latch ready(2);
        std::expected<bool, Error> other = false;
        std::thread thread([&] {
            ready.arrive_and_wait();
            other = createAtomic(path, "other");
        });
        ready.arrive_and_wait();
        const auto own = createAtomic(path, "own");
        thread.join();

        REQUIRE(own);
        REQUIRE(other);
        REQUIRE(*own != *other);
        REQUIRE(readFile(path) == (*own ? "own" : "other"));
        REQUIRE(entryCount(directory) == 1);
    }
}

// A directory with a Japanese name, either directly in the temporary directory or so far below it that only paths
// which begin with `\\?\` work with Windows.
class Directory {
public:
    explicit Directory(bool deep) : top_(temp_.file(u8"日本")), path_(top_) {
        if (deep) path_ = path_ / std::wstring(100, L'x') / std::wstring(100, L'y') / std::wstring(100, L'z');
        std::filesystem::create_directories(verbatim(path_));
    }
    // TempDir cannot remove paths of this length.
    ~Directory() {
        std::error_code ignored;
        std::filesystem::remove_all(verbatim(top_), ignored);
    }
    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;

    const std::filesystem::path& path() const { return path_; }

    static std::wstring verbatim(const std::filesystem::path& path) { return LR"(\\?\)" + path.native(); }

private:
    testing::TempDir temp_;
    std::filesystem::path top_;
    std::filesystem::path path_;
};

// Looked at with the standard library, so that a call under test is not checked with another one.
bool present(const std::filesystem::path& path) { return std::filesystem::exists(Directory::verbatim(path)); }

void put(const std::filesystem::path& path, std::string_view content) { REQUIRE(writeAtomic(path, content)); }

std::optional<std::string> content(const std::filesystem::path& path) {
    const auto read = readFile(path);
    if (!read) return std::nullopt;
    return *read;
}

int64_t modifiedSeconds(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    REQUIRE(GetFileAttributesExW(Directory::verbatim(path).c_str(), GetFileExInfoStandard, &data));
    const uint64_t ticks = (uint64_t{data.ftLastWriteTime.dwHighDateTime} << 32) | data.ftLastWriteTime.dwLowDateTime;
    return static_cast<int64_t>(ticks / 10'000'000) - 11'644'473'600;
}

#define GENERATE_DIRECTORY()                 \
    const bool deep = GENERATE(false, true); \
    const Directory directory(deep);         \
    REQUIRE((directory.path().native().size() > 300) == deep)

TEST_CASE("Directories are created, also when some of them exist") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"新しい" / "b" / "c";

    CHECK_FALSE(isDirectory(path));
    REQUIRE(createDirectories(path));
    CHECK(std::filesystem::is_directory(Directory::verbatim(path)));
    CHECK(isDirectory(path));
    CHECK(createDirectories(path));
    CHECK(createDirectories(path / "d" / ""));  // with a separator at the end
    CHECK(isDirectory(path / "d"));
    CHECK(createDirectories({}));
    CHECK_FALSE(isDirectory({}));
}

TEST_CASE("A file in the way of a directory is an error") {
    GENERATE_DIRECTORY();
    const std::filesystem::path file = directory.path() / u8"ファイル";
    put(file, "kept");

    for (const std::filesystem::path& wanted : {file, file / "sub", file / "sub" / "below"}) {
        const auto created = createDirectories(wanted);
        REQUIRE_FALSE(created);
        CHECK(created.error().message.contains("(os error "));
    }
    CHECK_FALSE(isDirectory(file));
    CHECK(content(file) == "kept");
}

TEST_CASE("An empty file is created only where there is nothing") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"新規.bin";

    CHECK(createEmptyFile(path) == true);
    CHECK(content(path) == "");
    CHECK(createEmptyFile(path) == false);

    put(path, "content");
    CHECK(createEmptyFile(path) == false);
    CHECK(content(path) == "content");
    CHECK(createEmptyFile(directory.path() / u8"新規.BIN") == false);  // names are compared without case
    CHECK(content(path) == "content");

    const std::filesystem::path folder = directory.path() / "folder";
    REQUIRE(createDirectories(folder));
    put(folder / "inside", "kept");
    CHECK(createEmptyFile(folder) == false);
    CHECK(content(folder / "inside") == "kept");

    const auto below_missing = createEmptyFile(directory.path() / "missing" / "file");
    REQUIRE_FALSE(below_missing);
    CHECK(below_missing.error().message.starts_with("create " + pathText(directory.path() / "missing" / "file") +
                                                    ": "));
    CHECK_FALSE(present(directory.path() / "missing"));
}

TEST_CASE("The name of a device is taken") {
    GENERATE_DIRECTORY();
    CHECK(createEmptyFile(directory.path() / "NUL") == false);
    CHECK_FALSE(OutputFile::open(directory.path() / "NUL", 0));
    CHECK(fileSize(directory.path() / "NUL") == std::nullopt);
}

TEST_CASE("A link that leads nowhere is not followed") {
    GENERATE_DIRECTORY();
    const std::filesystem::path link = directory.path() / "link";
    const std::filesystem::path target = directory.path() / "target";
    if (!CreateSymbolicLinkW(Directory::verbatim(link).c_str(), Directory::verbatim(target).c_str(),
                             SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        SKIP("symbolic links cannot be created");
    }
    CHECK(createEmptyFile(link) == false);
    CHECK_FALSE(present(target));
}

TEST_CASE("Of two threads that create the same empty file one succeeds") {
    GENERATE_DIRECTORY();
    constexpr int kTrials = 50;
    for (int trial = 0; trial < kTrials; ++trial) {
        const std::filesystem::path path = directory.path() / std::to_string(trial);
        std::latch ready(2);
        std::expected<bool, Error> other = false;
        std::thread thread([&] {
            ready.arrive_and_wait();
            other = createEmptyFile(path);
        });
        ready.arrive_and_wait();
        const auto own = createEmptyFile(path);
        thread.join();

        REQUIRE(own);
        REQUIRE(other);
        REQUIRE(*own != *other);
    }
}

TEST_CASE("The size of a file is told, and nothing where there is no file") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"大きさ";

    CHECK(fileSize(path) == std::nullopt);
    CHECK(fileSize(path / "below") == std::nullopt);
    CHECK(fileSize({}) == std::nullopt);
    CHECK(fileSize(directory.path()) == std::nullopt);
    put(path, "");
    CHECK(fileSize(path) == 0);
    put(path, "12345");
    CHECK(fileSize(path) == 5);
}

TEST_CASE("A file is removed, and a missing one is no error") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"削除";
    put(path, "x");

    REQUIRE(removeFile(path));
    CHECK_FALSE(present(path));
    CHECK(removeFile(path));
    CHECK(removeFile(path / "below"));

    REQUIRE(createDirectories(path));
    const auto removed = removeFile(path);
    REQUIRE_FALSE(removed);
    CHECK(removed.error().message.starts_with("delete " + pathText(path) + ": "));
    CHECK(isDirectory(path));
}

TEST_CASE("An output file appends to a file of the expected size, and empties it at the start") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"出力.bin";
    put(path, "old content");

    {
        auto file = OutputFile::open(path, 0);
        REQUIRE(file);
        CHECK(fileSize(path) == 0);
        REQUIRE(file->write("one "));
        REQUIRE(file->write(""));
        REQUIRE(file->write("two"));
        CHECK(content(path) == "one two");  // read while the file is open, without a buffer in between
        CHECK(file->close());
        CHECK(file->close());
        CHECK_FALSE(file->write("after"));
    }
    {
        auto file = OutputFile::open(path, 7);
        REQUIRE(file);
        REQUIRE(file->write(" three"));
        REQUIRE(file->close());
    }
    CHECK(content(path) == "one two three");

    for (const uint64_t offset : {1u, 12u, 14u, 100u}) {
        const auto file = OutputFile::open(path, offset);
        REQUIRE_FALSE(file);
        CHECK(file.error().message.starts_with("open " + pathText(path) + ": "));
    }
    CHECK(content(path) == "one two three");

    auto last = OutputFile::open(path, 13);
    REQUIRE(last);
    REQUIRE(last->close());
    CHECK(removeFile(path));
    CHECK_FALSE(present(path));
}

TEST_CASE("An output file does not create a file") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / "missing";
    CHECK_FALSE(OutputFile::open(path, 0));
    CHECK_FALSE(OutputFile::open(path, 5));
    CHECK_FALSE(OutputFile::open(directory.path(), 0));
    CHECK_FALSE(present(path));
}

TEST_CASE("A file that is being written cannot be opened for writing again") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"出力.bin";
    put(path, "");

    auto first = OutputFile::open(path, 0);
    REQUIRE(first);
    REQUIRE(first->write("written"));
    // At the start, which would empty the file, and at the end, where a part is continued.
    for (const uint64_t offset : {0u, 7u}) {
        const auto second = OutputFile::open(path, offset);
        REQUIRE_FALSE(second);
        CHECK(second.error().message.starts_with("open " + pathText(path) + ": "));
        CHECK(second.error().message.ends_with("(os error 32)"));  // ERROR_SHARING_VIOLATION
        CHECK(content(path) == "written");
    }
    REQUIRE(first->write(" on"));
    CHECK(content(path) == "written on");
    REQUIRE(first->close());

    auto continued = OutputFile::open(path, 10);
    REQUIRE(continued);
    REQUIRE(continued->close());
    auto emptied = OutputFile::open(path, 0);
    REQUIRE(emptied);
    CHECK(fileSize(path) == 0);
}

TEST_CASE("Others may rename and delete a file that is being written") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / "file";
    const std::filesystem::path moved = directory.path() / "moved";
    put(path, "");

    auto file = OutputFile::open(path, 0);
    REQUIRE(file);
    REQUIRE(renameFile(path, moved));
    REQUIRE(file->write("data"));
    CHECK(content(moved) == "data");
    REQUIRE(removeFile(moved));
    CHECK(file->close());
    CHECK_FALSE(present(moved));
    CHECK_FALSE(present(path));
}

TEST_CASE("Renaming and copying replace nothing") {
    GENERATE_DIRECTORY();
    const std::filesystem::path source = directory.path() / u8"元";
    const std::filesystem::path other = directory.path() / u8"別";
    const std::filesystem::path folder = directory.path() / "folder";
    put(source, "source");
    put(other, "other");
    REQUIRE(createDirectories(folder));

    for (const std::filesystem::path& target : {other, folder}) {
        const auto renamed = renameFile(source, target);
        REQUIRE_FALSE(renamed);
        CHECK(renamed.error().message.starts_with("rename " + pathText(source) + " to " + pathText(target) + ": "));
        const auto copied = copyFile(source, target);
        REQUIRE_FALSE(copied);
        CHECK(copied.error().message.starts_with("copy " + pathText(source) + " to " + pathText(target) + ": "));
    }
    CHECK(content(source) == "source");
    CHECK(content(other) == "other");
    CHECK(isDirectory(folder));

    CHECK_FALSE(renameFile(directory.path() / "missing", directory.path() / "new"));
    CHECK_FALSE(copyFile(directory.path() / "missing", directory.path() / "new"));
    CHECK_FALSE(present(directory.path() / "new"));

    REQUIRE(renameFile(source, folder / "renamed"));
    CHECK_FALSE(present(source));
    CHECK(content(folder / "renamed") == "source");
}

TEST_CASE("A copy has the content and the modified time of the file") {
    GENERATE_DIRECTORY();
    const std::filesystem::path source = directory.path() / "source";
    const std::filesystem::path target = directory.path() / u8"写し";
    put(source, "data");
    REQUIRE(setModifiedTime(source, *parseTimestamp("2001-02-03T04:05:06Z")));

    REQUIRE(copyFile(source, target));
    CHECK(content(source) == "data");
    CHECK(content(target) == "data");
    CHECK(modifiedSeconds(target) == 981'173'106);
}

TEST_CASE("A copy that fails leaves no file") {
    GENERATE_DIRECTORY();
    const std::filesystem::path source = directory.path() / "source";
    const std::filesystem::path target = directory.path() / "target";
    constexpr DWORD kSize = 8 * 1024 * 1024;
    put(source, std::string(kSize, 'x'));

    // A lock on the second half makes reading fail after a part has been copied.
    const HANDLE holder =
            CreateFileW(Directory::verbatim(source).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(holder != INVALID_HANDLE_VALUE);
    OVERLAPPED position{};
    position.Offset = kSize / 2;
    REQUIRE(LockFileEx(holder, LOCKFILE_EXCLUSIVE_LOCK, 0, kSize / 2, 0, &position));
    const auto copied = copyFile(source, target);
    CloseHandle(holder);

    CHECK_FALSE(copied);
    CHECK_FALSE(present(target));
}

TEST_CASE("The modified time of a file is set") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"時刻";
    put(path, "x");

    REQUIRE(setModifiedTime(path, *parseTimestamp("2015-10-21T07:28:00Z")));
    CHECK(modifiedSeconds(path) == 1'445'412'480);
    CHECK_FALSE(setModifiedTime(directory.path() / "missing", now()));
    CHECK_FALSE(present(directory.path() / "missing"));
}

TEST_CASE("Lines are appended to a file, which is created") {
    GENERATE_DIRECTORY();
    const std::filesystem::path path = directory.path() / u8"記録.jsonl";

    REQUIRE(appendLine(path, "first"));
    CHECK(content(path) == "first\n");
    REQUIRE(appendLine(path, "\xE4\xBA\x8C"));
    CHECK(content(path) == "first\n\xE4\xBA\x8C\n");

    CHECK_FALSE(appendLine(directory.path() / "missing" / "file", "x"));
    CHECK_FALSE(appendLine(directory.path(), "x"));
}

TEST_CASE("A path is shown as UTF-8, with an unpaired surrogate replaced") {
    CHECK(pathText(std::filesystem::path(u8"日本")) == "日本");
    CHECK(pathText(std::filesystem::path(std::wstring(1, static_cast<wchar_t>(0xD800)))) == "\uFFFD");
}

}  // namespace
}  // namespace dwso
