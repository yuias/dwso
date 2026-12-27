#include "tui/fit.h"

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

namespace dwso {
namespace {

TEST_CASE("a name keeps its extension, and no character of two columns is halved") {
    // The name has three columns: its second character would need the third and the fourth.
    CHECK(fitName("ああああ.zip", 8) == "あ….zip");
    CHECK(fitName("ああああ.zip", 9) == "ああ….zip");
    CHECK(fitName("ああああ.zip", 12) == "ああああ.zip");
}

TEST_CASE("a name without a short extension is cut at its end") {
    CHECK(fitName("日本語のファイル名", 8) == "日本語…");
    CHECK(fitName("v1.this is not an extension", 10) == "v1.this i…");
}

TEST_CASE("nothing of a name fits into no column") { CHECK(fitName("abc.zip", 0).empty()); }

TEST_CASE("a text is cut between two characters") {
    // Each か with its combining mark is one character of two columns.
    CHECK(fitText("か\u3099か\u3099か\u3099", 5) == "か\u3099か\u3099…");
}

TEST_CASE("a text without blanks is wrapped between two characters, and none is halved") {
    CHECK(wrapText("abあいう", 5) == std::vector<std::string>{"abあ", "いう"});
    CHECK(wrapText("", 5) == std::vector<std::string>{""});
}

TEST_CASE("control characters are not drawn") { CHECK(fitText("a\033[2J\r\nb", 10) == "a[2Jb"); }

}  // namespace
}  // namespace dwso
