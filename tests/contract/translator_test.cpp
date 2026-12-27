#include "contract/translator.h"

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>

// As in contract/translator.cpp, so that there is one build of the library in a program.
#define TOML_ENABLE_WINDOWS_COMPAT 0
#define TOML_EXCEPTIONS 0
#include <toml++/toml.hpp>

namespace dwso {
namespace {

// clang calls #embed an extension of C++, also where C++26 has it.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
constexpr unsigned char kEnglish[] = {
#embed "../../locales/en.toml"
};
constexpr unsigned char kJapanese[] = {
#embed "../../locales/ja.toml"
};
#pragma clang diagnostic pop

// The ids of a message file, each with the names of the placeholders of its message.
template <size_t N>
std::map<std::string, std::set<std::string>> placeholdersById(const unsigned char (&bytes)[N]) {
    const toml::parse_result document = toml::parse(std::string_view(reinterpret_cast<const char*>(bytes), N));
    REQUIRE(document.succeeded());
    std::map<std::string, std::set<std::string>> found;
    for (const auto& [id, value] : document.table()) {
        REQUIRE(value.is_string());
        const std::string_view message = value.as_string()->get();
        std::set<std::string>& names = found[std::string(id.str())];
        for (size_t open = message.find("{{."); open != std::string_view::npos; open = message.find("{{.", open + 3)) {
            const size_t close = message.find("}}", open + 3);
            REQUIRE(close != std::string_view::npos);
            names.emplace(message.substr(open + 3, close - open - 3));
        }
    }
    return found;
}

TEST_CASE("The English and the Japanese messages have the same ids, each with the same placeholders") {
    const auto english = placeholdersById(kEnglish);
    const auto japanese = placeholdersById(kJapanese);

    for (const auto& [id, names] : english) {
        INFO(id);
        REQUIRE(japanese.contains(id));
        CHECK(japanese.at(id) == names);
    }
    CHECK(japanese.size() == english.size());
}

TEST_CASE("A message is given in the language of the translator") {
    CHECK(Translator("en", {}).text("cmd-error-invalid-uuid") == "Invalid UUID");
    CHECK(Translator("ja", {}).text("cmd-error-invalid-uuid") == "無効なUUID");
}

TEST_CASE("A placeholder of a message is replaced by its argument") {
    CHECK(Translator("en", {}).text("cmd-error-folder-not-found", {{"folder", "Docs"}}) == "Folder 'Docs' not found");
}

TEST_CASE("An override file replaces the messages that it has, and leaves the others") {
    const Translator translator("ja", {.ja = "cmd-error-invalid-uuid = \"UUIDが違う\"\n"});

    CHECK(translator.text("cmd-error-invalid-uuid") == "UUIDが違う");
    CHECK(translator.text("cmd-error-invalid-config") == "無効な設定フォーマット");
    CHECK(translator.problems().empty());
}

TEST_CASE("An override file that is no table of texts is left out as a whole and named") {
    const Translator translator("en", {.en = "cmd-error-invalid-uuid = \"changed\"\n[section]\nother = \"x\"\n"});

    CHECK(translator.text("cmd-error-invalid-uuid") == "Invalid UUID");
    REQUIRE(translator.problems().size() == 1);
    CHECK(translator.problems()[0].starts_with("ignoring locale override en.toml: "));
}

TEST_CASE("A message that there is not is shown as missing with its id") {
    CHECK(Translator("ja", {}).text("x") == "[missing: x]");
}

}  // namespace
}  // namespace dwso
