#include "model/http_advice.h"

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

TEST_CASE("A status has its title and what the user can do about it") {
    const HttpAdvice missing = httpAdvice(404);

    CHECK(missing.title == "Not Found");
    CHECK(missing.advice == "The file no longer exists at this URL.");
}

}  // namespace
}  // namespace dwso
