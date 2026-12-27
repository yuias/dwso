#include "contract/translator.h"

#include <catch2/catch_test_macros.hpp>

namespace dwso {
namespace {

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
