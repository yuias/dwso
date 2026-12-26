#include "base/error.h"

#include <catch2/catch_test_macros.hpp>
#include <system_error>

namespace dwso {
namespace {

TEST_CASE("A system error is described in English with its number") {
    CHECK(errorText({5, std::system_category()}) == "permission denied (os error 5)");
    CHECK(errorText({2, std::system_category()}) == "no such file or directory (os error 2)");
}

TEST_CASE("A system error without a generic condition has no text of its own") {
    // ERROR_FILE_CORRUPT
    CHECK(errorText({1392, std::system_category()}) == "unknown error (os error 1392)");
}

}  // namespace
}  // namespace dwso
