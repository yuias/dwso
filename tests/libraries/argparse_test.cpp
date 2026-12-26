#include <argparse/argparse.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

namespace {

struct Arguments {
    std::optional<std::string> config;
    std::string key;
    std::string value;
    std::vector<std::string> headers;
};

// The commands "add URL" and "config set KEY VALUE". argparse has no option that all commands accept, so every command
// gets its own copy and the values are merged.
Arguments parse(std::initializer_list<const char*> arguments) {
    constexpr auto kHelp = argparse::default_arguments::help;
    argparse::ArgumentParser global("global", "", argparse::default_arguments::none);
    global.add_argument("--config");
    argparse::ArgumentParser program("dwso", "0.1.0", kHelp);
    argparse::ArgumentParser add("add", "", kHelp);
    argparse::ArgumentParser config("config", "", kHelp);
    argparse::ArgumentParser set("set", "", kHelp);
    for (argparse::ArgumentParser* parser : {&program, &add, &config, &set}) parser->add_parents(global);
    add.add_argument("url");
    add.add_argument("--header").append();
    set.add_argument("key");
    set.add_argument("value");
    config.add_subparser(set);
    program.add_subparser(add);
    program.add_subparser(config);

    std::vector<std::string> command_line{"dwso"};
    command_line.insert(command_line.end(), arguments.begin(), arguments.end());
    program.parse_args(command_line);

    Arguments parsed;
    // The value given last on the command line is that of the innermost command.
    for (const argparse::ArgumentParser* parser : {&set, &config, &add, &program}) {
        if (!parsed.config) parsed.config = parser->present("--config");
    }
    if (program.is_subcommand_used(add)) parsed.headers = add.get<std::vector<std::string>>("--header");
    if (program.is_subcommand_used(config) && config.is_subcommand_used(set)) {
        parsed.key = set.get("key");
        parsed.value = set.get("value");
    }
    return parsed;
}

using Catch::Matchers::ContainsSubstring;

}  // namespace

TEST_CASE("argparse accepts a global option before, inside and after a nested command") {
    const Arguments after = parse({"config", "set", "download.max_concurrent", "4", "--config", "D"});
    CHECK(after.key == "download.max_concurrent");
    CHECK(after.value == "4");
    CHECK(after.config == "D");

    CHECK(parse({"config", "--config", "D", "set", "k", "v"}).config == "D");
    CHECK(parse({"--config", "D", "config", "set", "k", "v"}).config == "D");
    CHECK(parse({"--config", "A", "config", "set", "k", "v", "--config", "B"}).config == "B");
}

TEST_CASE("argparse takes --name=value for an option of any command") {
    CHECK(parse({"--config=D", "config", "set", "k", "v"}).config == "D");
    CHECK(parse({"config", "set", "k", "v", "--config=D"}).config == "D");
    CHECK(parse({"add", "u", "--header=X-Key: a=b"}).headers == std::vector<std::string>{"X-Key: a=b"});
    CHECK(parse({"config", "set", "k", "-1"}).value == "-1");
}

// The next two tests record what argparse cannot do. No command needs such a value: a file name can be written as ./-x.
TEST_CASE("argparse rejects an option value that begins with a hyphen, even after '='") {
    CHECK_THROWS_WITH(parse({"add", "u", "--header=--value=x"}), ContainsSubstring("Too few arguments"));
    CHECK_THROWS_WITH(parse({"add", "u", "--header=-x"}), ContainsSubstring("Too few arguments"));
}

TEST_CASE("argparse cannot take a positional value that begins with a hyphen, because it does not know '--'") {
    CHECK_THROWS_WITH(parse({"config", "set", "k", "--value=x"}), ContainsSubstring("Unknown argument: --value=x"));
    CHECK_THROWS_WITH(parse({"config", "set", "k", "--", "--value=x"}), ContainsSubstring("Unknown argument: --"));
}
