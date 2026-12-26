#include "base/lowercase.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <string>
#include <string_view>

#include "base/utf.h"

namespace dwso {
namespace {

using std::string_literals::operator""s;

// FNV-1a over the lower-case form of each character, alone and around a capital sigma, which covers every mapping and
// every case of the sigma rule. Another implementation of the rules of Unicode 18.0.0 computed the expected number; it
// changes when lowercase.inc is made for another version.
TEST_CASE("Every character and every rule of its context lower-cases as Unicode says") {
    uint64_t hash = 0xcbf29ce484222325;
    const auto mix = [&hash](uint8_t byte) {
        hash ^= byte;
        hash *= 0x100000001b3;
    };
    const auto add = [&mix](std::string_view text) {
        for (const char byte : toLowercase(text)) mix(static_cast<uint8_t>(byte));
        mix(0xFF);
    };

    std::string character;
    std::string text;
    for (char32_t code = 0; code <= 0x10FFFF; ++code) {
        if (code == 0xD800) code = 0xE000;  // surrogates are not characters
        character.clear();
        appendUtf8(character, code);
        add(character);
        text = "aΣ";
        text += character;
        add(text);
        text += 'a';
        add(text);
        text = character;
        text += "Σ";
        add(text);
        text = "a";
        text += character;
        text += "Σ";
        add(text);
    }
    CHECK(hash == 0x4a09109e7afe41cd);
}

TEST_CASE("A capital sigma takes the final form only at the end of a word") {
    CHECK(toLowercase("ΟΔΟΣ") == "οδος");
    CHECK(toLowercase("ΟΔΟΣ.TXT") == "οδοσ.txt");  // a point does not end a word
    CHECK(toLowercase("ΟΔΟΣ\\A") == "οδος\\a");    // a backslash does
    CHECK(toLowercase("Σ") == "σ");                // no cased character before it
    CHECK(toLowercase("ΣΑΣ Σ") == "σας σ");
}

TEST_CASE("Characters outside ASCII lower-case") {
    CHECK(toLowercase("İ") == "i\u0307");
    CHECK(toLowercase("ẞ") == "ß");
    CHECK(toLowercase("\u212A") == "k");  // the Kelvin sign
    CHECK(toLowercase("Ａ") == "ａ");
    CHECK(toLowercase("\U00010400") == "\U00010428");
    CHECK(toLowercase("設定フォルダー😀") == "設定フォルダー😀");
}

TEST_CASE("ASCII lower-cases and keeps everything that is not a capital letter") {
    CHECK(toLowercase("") == "");
    CHECK(toLowercase("@AZ[`az{ 09_\\/.\0\x7F"s) == "@az[`az{ 09_\\/.\0\x7F"s);
}

TEST_CASE("Ill-formed UTF-8 lower-cases to replacement characters") {
    CHECK(toLowercase("A\x80\xE3\x81Z") == "a\uFFFD\uFFFDz");
}

}  // namespace
}  // namespace dwso
