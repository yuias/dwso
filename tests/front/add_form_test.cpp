#include "front/add_form.h"

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

TEST_CASE("A range says how many downloads it writes out, and the names of the first and the last") {
    const std::optional<RangeFacts> range = rangeOf("  http://host.test/part[08-11].zip ");
    REQUIRE(range.has_value());
    CHECK(range->count == 4);
    CHECK(range->first == "part08.zip");
    CHECK(range->last == "part11.zip");
}

TEST_CASE("A URL without a range has no facts of one") {
    CHECK_FALSE(rangeOf("http://host.test/file.zip").has_value());
}

TEST_CASE("A range that cannot be expanded counts nothing") {
    const std::optional<RangeFacts> range = rangeOf("http://host.test/part[9-1].zip");
    REQUIRE(range.has_value());
    CHECK(range->count == 0);
}

TEST_CASE("A text that is no URL of a download is refused") {
    CHECK(addProblem("host.test/file.zip", false) == AddProblem::Url);
}

TEST_CASE("A range that cannot be expanded is refused only where it is to be taken") {
    CHECK(addProblem("http://host.test/part[9-1].zip", true) == AddProblem::Range);
    CHECK_FALSE(addProblem("http://host.test/part[9-1].zip", false).has_value());
}

TEST_CASE("A preview shows the name of the server as the download would take it, else that of the URL") {
    const std::string url = "http://host.test/get?id=1";
    CHECK(previewName({.filename = "a:b.zip"}, url) == "a_b.zip");
    CHECK(previewName({}, url) == "get");
}

}  // namespace
}  // namespace dwso
