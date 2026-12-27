#include "model/naming.h"

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/utf.h"

namespace dwso {
namespace {

using std::string_literals::operator""s;

std::string repeated(std::string_view text, size_t count) {
    std::string result;
    for (size_t i = 0; i < count; ++i) result += text;
    return result;
}

size_t units(std::string_view name) { return toUtf16(name).size(); }

void checkSanitized(std::string_view input, std::string_view expected) {
    INFO("input: " << input);
    CHECK(sanitizeFilename(input) == expected);
    CHECK(sanitizeFilename(expected) == expected);
}

TEST_CASE("Characters that a name cannot have are replaced") {
    checkSanitized("file<name>.txt", "file_name_.txt");
    checkSanitized("path/to/file.txt", "path_to_file.txt");
    checkSanitized("drive:\\Windows\\file.exe", "drive__Windows_file.exe");
    checkSanitized("mixed/path\\file", "mixed_path_file");
    checkSanitized("file\0name.txt"s, "file_name.txt");
    checkSanitized(
            "test\x1F"
            "file.zip",
            "test_file.zip");
    checkSanitized("data\nnewline.txt", "data_newline.txt");
    checkSanitized("test|file*.zip  ", "test_file_.zip");
    checkSanitized("path/NUL:file?.txt", "path_NUL_file_.txt");
    checkSanitized("a\"b", "a_b");
    checkSanitized(
            "a\x7F"
            "b\xC2\x80"
            "c\xC2\x9F"
            "d\xC2\xA0"
            "e",
            "a_b_c_d\xC2\xA0"
            "e");
    checkSanitized(
            "a\xFF"
            "b",
            "a\xEF\xBF\xBD"
            "b");
}

TEST_CASE("Other characters and names without an extension are kept") {
    for (const std::string_view name : {"ファイル名.txt", "テスト🎉.zip", "日本語ドキュメント.pdf", ".bashrc",
                                        "file.tar.gz", " leading space", "..a"}) {
        checkSanitized(name, name);
    }
}

TEST_CASE("Trailing dots and spaces go, and an empty name becomes an underscore") {
    checkSanitized("filename.txt...", "filename.txt");
    checkSanitized("filename   ", "filename");
    checkSanitized("test. . .", "test");
    checkSanitized("file .txt  ", "file .txt");
    for (const std::string_view name : {"", "   ", "...", ".", "..", " .. "}) checkSanitized(name, "_");
}

TEST_CASE("The name of a device gets an underscore") {
    checkSanitized("CON.txt", "_CON.txt");
    checkSanitized("COM1", "_COM1");
    checkSanitized("com1", "_com1");
    checkSanitized("Lpt9.x", "_Lpt9.x");
    checkSanitized("CON.txt.aux", "_CON.txt.aux");
    checkSanitized("LPT1.COM1", "_LPT1.COM1");
    checkSanitized("normal.CON.txt", "normal.CON.txt");
    checkSanitized("NUL ", "_NUL");
    checkSanitized("CON.", "_CON");
    checkSanitized("CON<>file.txt...", "CON__file.txt");
    checkSanitized("COM10", "COM10");
    checkSanitized("COM0", "COM0");
    checkSanitized("console.txt", "console.txt");
}

TEST_CASE("A long name is shortened to 255 UTF-16 units, keeping the extension") {
    CHECK(sanitizeFilename(std::string(300, 'a') + ".jpg") == std::string(251, 'a') + ".jpg");
    CHECK(sanitizeFilename(std::string(400, 'b')) == std::string(255, 'b'));
    CHECK(sanitizeFilename(repeated("あ", 300) + ".txt") == repeated("あ", 251) + ".txt");
    // A character of two units is not cut.
    CHECK(sanitizeFilename(repeated("🎉", 300)) == repeated("🎉", 127));
    CHECK(sanitizeFilename(repeated("🎉", 300) + ".txt") == repeated("🎉", 125) + ".txt");

    const std::string at_limit = std::string(251, 'c') + ".txt";
    CHECK(sanitizeFilename(at_limit) == at_limit);
    CHECK(sanitizeFilename("a." + std::string(300, 'e')) == "." + std::string(254, 'e'));
    CHECK(sanitizeFilename("a." + repeated("🎉", 300)) == "." + repeated("🎉", 127));
}

TEST_CASE("Shortening leaves no trailing space or dot and no name of a device") {
    CHECK(sanitizeFilename(std::string(254, 'a') + " b") == std::string(254, 'a'));
    // The extension leaves room for three characters of the stem, which are those of a device. With `_` in front,
    // the stem is shortened again.
    CHECK(sanitizeFilename("CONx." + std::string(251, 'e')) == "_CO." + std::string(251, 'e'));
    CHECK(sanitizeFilename("a." + std::string(253, 'e') + " f") == "." + std::string(253, 'e'));
}

TEST_CASE("A sanitised name is not changed by another call") {
    const std::string_view parts[] = {"a", " ", ".", "CON", "é", "🎉", "/", "e"};
    for (const std::string_view head : parts) {
        for (const std::string_view middle : parts) {
            for (const std::string_view tail : parts) {
                for (const size_t count : {1u, 100u, 130u, 251u, 252u, 253u, 254u, 255u, 256u}) {
                    const std::string name = std::string(head) + repeated(middle, count) + std::string(tail);
                    for (const std::string& input : {name, "CONy." + name, name + "." + repeated(tail, count)}) {
                        const std::string once = sanitizeFilename(input);
                        const bool stable = sanitizeFilename(once) == once;
                        const bool fits = units(once) <= 255;
                        const bool safe = !once.empty() && once.back() != '.' && once.back() != ' ' &&
                                          once.find_first_of("/\\:") == std::string::npos;
                        if (!stable || !fits || !safe) {
                            INFO("input: " << input);
                            REQUIRE(stable);
                            REQUIRE(fits);
                            REQUIRE(safe);
                        }
                    }
                }
            }
        }
    }
}

TEST_CASE("The name of a URL is its last segment up to the query, or download") {
    CHECK(filenameFromUrl("https://host/path/file.zip") == "file.zip");
    CHECK(filenameFromUrl("https://host/file.zip?a=1") == "file.zip");
    CHECK(filenameFromUrl("https://host/path/") == "download");
    CHECK(filenameFromUrl("https://host/") == "download");
    CHECK(filenameFromUrl("https://host/a?x=/b") == "b");
    CHECK(filenameFromUrl("https://host/a%20b#part") == "a%20b#part");
    CHECK(filenameFromUrl("no-slash") == "no-slash");
    CHECK(filenameFromUrl("") == "download");
}

TEST_CASE("A taken name gets the time before the extension, and then a number") {
    constexpr int64_t kTime = 1768053096643;
    const auto at = [&](std::string_view name, uint32_t number) { return candidateName(name, kTime, number); };
    CHECK(at("AAA.jpg", 0) == "AAA.jpg");
    CHECK(at("AAA.jpg", 1) == "AAA[1768053096643].jpg");
    CHECK(at("AAA", 1) == "AAA[1768053096643]");
    CHECK(at("file.tar.gz", 1) == "file.tar[1768053096643].gz");
    CHECK(at("pbsimg-AAA.jpg", 1) == "pbsimg-AAA[1768053096643].jpg");
    CHECK(at(".bashrc", 1) == ".bashrc[1768053096643]");

    CHECK(candidateName("a.txt", 123, 2) == "a[123](1).txt");
    CHECK(candidateName("a.txt", 123, 3) == "a[123](2).txt");
    CHECK(candidateName("noext", 123, 3) == "noext[123](2)");
    CHECK(candidateName(".bashrc", 123, 4) == ".bashrc[123](3)");
    CHECK(candidateName("a.txt", 123, 10'001) == "a[123](10000).txt");
    CHECK_FALSE(candidateName("a.txt", 123, 10'002));
}

TEST_CASE("The names to try for a long name fit 255 UTF-16 units and differ") {
    for (const std::string& name : {std::string(255, 'a'), std::string(251, 'a') + ".txt", repeated("🎉", 127),
                                    repeated("🎉", 125) + ".txt", "a." + std::string(253, 'e'),
                                    "." + std::string(254, 'e'), std::string(240, 'a') + "." + repeated("あ", 14)}) {
        INFO("name: " << name);
        REQUIRE(sanitizeFilename(name) == name);
        std::set<std::string> names;
        for (const uint32_t number : {0u, 1u, 2u, 10u, 101u, 10'001u}) {
            const auto candidate = candidateName(name, 1768053096643, number);
            REQUIRE(candidate);
            CHECK(units(*candidate) <= 255);
            CHECK(sanitizeFilename(*candidate) == *candidate);
            names.insert(*candidate);
        }
        CHECK(names.size() == 6);
    }
    CHECK(candidateName(std::string(251, 'a') + ".txt", 123, 1) == std::string(246, 'a') + "[123].txt");
    CHECK(candidateName(repeated("🎉", 127), 123, 1) == repeated("🎉", 125) + "[123]");
}

}  // namespace
}  // namespace dwso
