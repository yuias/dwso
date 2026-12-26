#include <toml++/toml.hpp>

#include <catch2/catch_test_macros.hpp>
#include <sstream>
#include <string>
#include <string_view>

namespace {

constexpr std::string_view kConfig = R"(# Settings of the program.
[gui]
font = "メイリオ"

[download]
retry_count = 3
max_concurrent = 8  # for each host
)";

}  // namespace

TEST_CASE("toml++ reads a table") {
    const toml::table config = toml::parse(kConfig);

    CHECK(config["download"]["max_concurrent"].value<int>() == 8);
    CHECK(config["gui"]["font"].value<std::string>() == "メイリオ");
    CHECK_FALSE(config["gui"]["size"].value<int>().has_value());
}

// The saved text is compared as a whole, to record what a save does to a file that a user has edited.
TEST_CASE("toml++ saves a table without the comments and with the keys sorted") {
    toml::table config = toml::parse(kConfig);
    config["download"].as_table()->insert_or_assign("retry_count", 5);

    std::ostringstream saved;
    saved << config;

    CHECK(saved.str() == R"([download]
max_concurrent = 8
retry_count = 5

[gui]
font = 'メイリオ')");
    CHECK(toml::parse(saved.str()) == config);
}
