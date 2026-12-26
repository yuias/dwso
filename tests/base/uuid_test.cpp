#include "base/uuid.h"

#include <catch2/catch_test_macros.hpp>
#include <string_view>

namespace dwso {
namespace {

constexpr std::string_view kText = "0123abcd-4567-89ef-fedc-ba9876543210";

TEST_CASE("All forms of a UUID are read") {
    const auto uuid = Uuid::parse(kText);
    REQUIRE(uuid);
    CHECK(uuid->bytes[0] == 0x01);
    CHECK(uuid->bytes[15] == 0x10);
    CHECK(uuid->text() == kText);
    CHECK(Uuid::parse("0123abcd456789effedcba9876543210") == uuid);
    CHECK(Uuid::parse("{0123abcd-4567-89ef-fedc-ba9876543210}") == uuid);
    CHECK(Uuid::parse("urn:uuid:0123abcd-4567-89ef-fedc-ba9876543210") == uuid);
    CHECK(Uuid::parse("URN:UUID:0123abcd-4567-89ef-fedc-ba9876543210") == uuid);
    CHECK(Uuid::parse("0123ABCD-4567-89EF-FEDC-BA9876543210") == uuid);
}

TEST_CASE("Other texts are not read as a UUID") {
    for (const std::string_view text : {
                 "",
                 "0123abcd-4567-89ef-fedc-ba987654321",    // too short
                 "0123abcd-4567-89ef-fedc-ba98765432100",  // too long
                 "0123abcd-4567-89ef-fedc-ba987654321g",
                 "0123abcd4-567-89ef-fedc-ba9876543210",  // a hyphen in another place
                 "0123abcd_4567_89ef_fedc_ba9876543210",
                 "{0123abcd456789effedcba9876543210}",  // braces only around the form with hyphens
                 "{0123abcd-4567-89ef-fedc-ba9876543210)",
                 "urn:guid:0123abcd-4567-89ef-fedc-ba9876543210",
                 "urn:uuid:0123abcd456789effedcba9876543210",
                 " 0123abcd-4567-89ef-fedc-ba9876543210",
         }) {
        INFO(text);
        CHECK_FALSE(Uuid::parse(text));
    }
}

TEST_CASE("A random UUID has version 4 and differs from the next one") {
    const Uuid first = Uuid::random();
    const Uuid second = Uuid::random();
    CHECK(first != second);
    for (const Uuid& uuid : {first, second}) {
        CHECK((uuid.bytes[6] >> 4) == 4);
        CHECK((uuid.bytes[8] >> 6) == 0b10);
        CHECK(Uuid::parse(uuid.text()) == uuid);
    }
}

}  // namespace
}  // namespace dwso
