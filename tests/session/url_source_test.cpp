#include "session/url_source.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "contract/notice.h"
#include "contract/notice_text.h"
#include "contract/translator.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

TEST_CASE("1,001 links are cut to 1,000, and the notice says so") {
    std::string text;
    for (int i = 0; i <= 1000; ++i) text += std::format("http://host.test/{}.bin\n", i);

    const FoundUrls found = urlsOfText(text);

    REQUIRE(found.urls.size() == 1000);
    CHECK(found.urls.back() == "http://host.test/999.bin");
    const Notice notice = notice::Added{.folder = "default", .summary = found.summary};
    CHECK(isError(notice));
    const Translator translator("en", {});
    CHECK(noticeText(translator, notice) == translator.text("status-add-truncated", {{"count", "1000"}}));
}

TEST_CASE("a range in a link is written out") {
    CHECK(urlsOfText("http://host.test/part[1-3].bin").urls == std::vector<std::string>{"http://host.test/part1.bin",
                                                                                        "http://host.test/part2.bin",
                                                                                        "http://host.test/part3.bin"});
}

TEST_CASE("a range that cannot be written out is counted and adds nothing") {
    const FoundUrls found = urlsOfText("http://host.test/[3-1].bin http://host.test/b.bin");

    CHECK(found.urls == std::vector<std::string>{"http://host.test/b.bin"});
    CHECK(found.summary.invalid_ranges == 1);
}

std::vector<std::string> urlsOfDropped(DroppedData data, const DroppedFiles& files = {}) {
    return urlsOfInput(std::move(data), files).urls;
}

const DroppedFiles kOneFile{.read = {{.path = "a.txt", .content = "http://host.test/file.bin"}}};

TEST_CASE("a drop takes the first format that has a URL") {
    CHECK(urlsOfDropped({.url = "file:///page.html",
                         .moz_url = "file:///page.html\ntitle",
                         .text = "http://host.test/a.bin\r\nhttp://host.test/b.bin",
                         .url_narrow = "http://host.test/narrow.bin"}) ==
          std::vector<std::string>{"http://host.test/a.bin", "http://host.test/b.bin"});
}

TEST_CASE("the URLs of dropped files come before those of the text") {
    CHECK(urlsOfDropped({.text = "http://host.test/text.bin"}, kOneFile) ==
          std::vector<std::string>{"http://host.test/file.bin"});
}

TEST_CASE("the title of a link of text/x-moz-url is not taken") {
    CHECK(urlsOfDropped({.moz_url = "http://host.test/a.bin\nhttp://host.test/title"}) ==
          std::vector<std::string>{"http://host.test/a.bin"});
}

TEST_CASE("a .url and a .txt file are read together, and a folder and a .zip are counted") {
    testing::TempDir directory;
    const auto write = [&](const char* name, std::string_view content) {
        const std::filesystem::path path = directory.path() / name;
        std::ofstream(path, std::ios::binary) << content;
        return path;
    };
    const DroppedData data{.paths = {write("a.url", "[InternetShortcut]\r\nURL=http://host.test/a.bin\r\n"),
                                     write("B.TXT", "http://host.test/b.bin\nhttp://host.test/c.bin"),
                                     write("pack.zip", "PK"), directory.path()},
                           .skipped_paths = 2};

    const FoundUrls found = urlsOfInput(data, readDroppedFiles(data.paths));

    CHECK(found.urls ==
          std::vector<std::string>{"http://host.test/a.bin", "http://host.test/b.bin", "http://host.test/c.bin"});
    // The two that the drop left out too.
    CHECK(found.skipped_files == 4);
    CHECK(found.too_large == 0);
}

TEST_CASE("a dropped file above 1 MiB is counted as too large") {
    testing::TempDir directory;
    const std::filesystem::path path = directory.path() / "big.txt";
    std::ofstream(path, std::ios::binary) << std::string(kMaxDroppedFileBytes + 1, 'x');

    const DroppedFiles files = readDroppedFiles({path});

    CHECK(files.read.empty());
    CHECK(files.too_large == 1);
}

TEST_CASE("the links of the HTML of a paste are taken only when its text has none") {
    const std::string html = R"(<p><a href="http://host.test/linked.bin">first</a></p>)";
    CHECK(urlsOfInput(PastedData{.text = "first", .html = html}, {}).urls ==
          std::vector<std::string>{"http://host.test/linked.bin"});
    CHECK(urlsOfInput(PastedData{.text = "http://host.test/typed.bin", .html = html}, {}).urls ==
          std::vector<std::string>{"http://host.test/typed.bin"});
}

TEST_CASE("the links of HTML are the values of href of its anchors, each once, with their references read") {
    const char* const html =
            R"html(<A class=x HREF="http://host.test/a?x=1&amp;y=2">first</A><a href='http://host.test/b'>second</a>)html"
            R"html(<a href=http://host.test/c>third</a><a href="http://host.test/a?x=1&#38;y=2">again</a>)html"
            R"html(<a href="javascript:void(0)">js</a><abbr href="http://host.test/no">x</abbr>)html"
            R"html(<!-- <a href="http://host.test/old"> -->)html";
    CHECK(htmlLinks(html) ==
          std::vector<std::string>{"http://host.test/a?x=1&y=2", "http://host.test/b", "http://host.test/c"});
}

TEST_CASE("HTML that is cut inside a tag gives no link") {
    for (const char* const cut : {"<a", "<a href=", R"(<a href="http://host.test/a)", "<a href=http://host.test/a",
                                  "<a href='http://host.test/a'", "<!-- <a href"}) {
        CAPTURE(cut);
        CHECK(htmlLinks(cut).empty());
    }
}

}  // namespace
}  // namespace dwso
