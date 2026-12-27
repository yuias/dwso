#include "session/url_source.h"

#include <catch2/catch_test_macros.hpp>
#include <format>
#include <string>
#include <vector>

#include "contract/notice.h"
#include "contract/notice_text.h"
#include "contract/translator.h"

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

}  // namespace
}  // namespace dwso
