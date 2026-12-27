// A fake stands for the data of a drag; no clipboard and no other program is involved.

#include "shell/windows/drop_data.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#include "fake_data.h"

namespace dwso {
namespace {

using testing::dropBlock;
using testing::FakeData;
using testing::Offer;
using testing::registeredFormat;
using testing::utf16Bytes;

constexpr UINT kCodePage = 932;
// 日本語 in code page 932.
const std::string kNihongo = "\x93\xFA\x96\x7B\x8C\xEA";

TEST_CASE("A drop gives the text of each format up to its terminator") {
    std::string url = utf16Bytes(u"https://example.com/a.zip");
    url += std::string(2, '\0') + utf16Bytes(u"left over");
    FakeData data({{.format = registeredFormat(L"UniformResourceLocatorW"), .bytes = url},
                   {.format = registeredFormat(L"text/x-moz-url"), .bytes = utf16Bytes(u"https://b\nTitle")},
                   // No terminator at all.
                   {.format = CF_UNICODETEXT, .bytes = utf16Bytes(u"text 日")}});

    const DroppedData dropped = readDrop(data, kCodePage);

    CHECK(dropped.url == "https://example.com/a.zip");
    CHECK(dropped.moz_url == "https://b\nTitle");
    CHECK(dropped.text == "text 日");
}

TEST_CASE("The narrow formats and file names are read with the code page") {
    FakeData data({{.format = registeredFormat(L"UniformResourceLocator"), .bytes = "https://example.com/" + kNihongo},
                   {.format = CF_TEXT, .bytes = kNihongo},
                   {.format = CF_HDROP, .bytes = dropBlock({R"(\\example-nas\media\)" + kNihongo + ".url"}, false)}});

    const DroppedData dropped = readDrop(data, kCodePage);

    CHECK(dropped.url_narrow == "https://example.com/日本語");
    CHECK(dropped.text == "日本語");
    CHECK(dropped.paths == std::vector<std::filesystem::path>{LR"(\\example-nas\media\日本語.url)"});
}

TEST_CASE("A format above 1 MiB is counted and left out") {
    FakeData data({{.format = CF_TEXT, .bytes = std::string(kMaxDropBytes + 2, 'a')}});

    const DroppedData dropped = readDrop(data, kCodePage);

    CHECK_FALSE(dropped.text);
    CHECK(dropped.too_large == 1);
}

TEST_CASE("The 65th path is counted and not taken") {
    std::vector<std::string> names;
    for (int i = 0; i < 65; ++i) {
        const std::wstring name = std::format(LR"(\\example-nas\media\{}.txt)", i);
        names.push_back(utf16Bytes({reinterpret_cast<const char16_t*>(name.data()), name.size()}));
    }
    FakeData data({{.format = CF_HDROP, .bytes = dropBlock(names, true)}});

    const DroppedData dropped = readDrop(data, kCodePage);

    CHECK(dropped.paths.size() == 64);
    CHECK(dropped.skipped_paths == 1);
}

TEST_CASE("A format that comes as a stream is read from its start") {
    FakeData data({{.format = CF_UNICODETEXT, .bytes = utf16Bytes(u"https://example.com/a"), .medium = TYMED_ISTREAM}});
    CHECK(readDrop(data, kCodePage).text == "https://example.com/a");
}

TEST_CASE("A path list that ends early gives the names that are whole") {
    std::string block = dropBlock({"whole", "cut"}, false);
    // Without the last two terminators.
    block.resize(block.size() - 2);
    CHECK(droppedPaths(block, kCodePage) == std::vector<std::filesystem::path>{"whole"});
}

TEST_CASE("A header that names a list outside its block gives no paths") {
    std::string block = dropBlock({"name"}, false);
    block[0] = '\x7F';  // the offset of the list
    CHECK(droppedPaths(block, kCodePage).empty());
}

}  // namespace
}  // namespace dwso
