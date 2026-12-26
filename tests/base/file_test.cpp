#include "base/file.h"

#include <windows.h>
#include <share.h>
#include <stdio.h>

#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <filesystem>
#include <iterator>
#include <latch>
#include <string>
#include <system_error>
#include <thread>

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

TEST_CASE("A path is shown as UTF-8, with an unpaired surrogate replaced") {
    CHECK(pathText(std::filesystem::path(u8"日本")) == "日本");
    CHECK(pathText(std::filesystem::path(std::wstring(1, static_cast<wchar_t>(0xD800)))) == "\uFFFD");
}

}  // namespace
}  // namespace dwso
