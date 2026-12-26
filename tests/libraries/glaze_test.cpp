#include <glaze/glaze.hpp>

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <optional>
#include <string>

// Not an unnamed namespace: glaze finds the names of the fields through a declaration that needs a type with linkage.
namespace glaze_test {

enum class Status { Pending, Completed };

struct Entry {
    std::string url;
    Status status = Status::Pending;
    std::optional<std::uint64_t> size = std::nullopt;
};

}  // namespace glaze_test

// Without this glaze writes an enumerator as its number.
template <>
struct glz::meta<glaze_test::Status> {
    using enum glaze_test::Status;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            enumerate("pending", Pending, "completed", Completed);
};

namespace {

using glaze_test::Entry;
using glaze_test::Status;

// By default glaze rejects a key that the struct does not have.
constexpr glz::opts kIgnoreUnknownKeys{.error_on_unknown_keys = false};

}  // namespace

TEST_CASE("glaze writes a struct to JSON and reads it back") {
    const Entry entry{.url = "https://example.com/日本.zip", .status = Status::Completed, .size = 42};

    const auto json = glz::write_json(entry);
    REQUIRE(json);
    CHECK(*json == R"({"url":"https://example.com/日本.zip","status":"completed","size":42})");

    Entry read;
    REQUIRE_FALSE(glz::read_json(read, *json));
    CHECK(read.url == entry.url);
    CHECK(read.status == Status::Completed);
    CHECK(read.size == 42U);
}

TEST_CASE("glaze leaves an unset optional field out") {
    const auto json = glz::write_json(Entry{.url = "a"});

    REQUIRE(json);
    CHECK(*json == R"({"url":"a","status":"pending"})");
}

TEST_CASE("glaze can ignore an unknown key") {
    const std::string json = R"({"url":"a","added_later":{"list":[1,null]},"status":"completed"})";

    Entry read;
    REQUIRE_FALSE(glz::read<kIgnoreUnknownKeys>(read, json));
    CHECK(read.url == "a");
    CHECK(read.status == Status::Completed);
    CHECK_FALSE(read.size.has_value());

    Entry strict;
    CHECK(glz::read_json(strict, json).ec == glz::error_code::unknown_key);
}
