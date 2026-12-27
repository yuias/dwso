#include "tui/input.h"

#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "tui/keys.h"

namespace dwso {
namespace {

using namespace std::string_view_literals;

using Events = std::vector<InputEvent>;
using Kind = input::Mouse::Kind;

InputEvent key(std::string_view text) {
    const std::optional<KeyPress> parsed = parseKey(text);
    REQUIRE(parsed);
    return *parsed;
}

TEST_CASE("what a console sends for a key is read as that key, with its modifiers") {
    struct Case {
        std::u16string_view units;
        std::string_view key;
    };
    const std::vector<Case> cases{
            {u"j", "j"},
            {u"G", "G"},
            {u" ", "Space"},
            {u"あ", "あ"},
            {u"\0"sv, "Ctrl+Space"},
            {u"\003", "Ctrl+c"},
            {u"\010", "Ctrl+h"},
            {u"\012", "Ctrl+j"},
            {u"\t", "Tab"},
            {u"\r", "Enter"},
            {u"\177", "Backspace"},
            {u"\033q", "Alt+q"},
            {u"\033\001", "Ctrl+Alt+a"},
            {u"\033\r", "Alt+Enter"},
            {u"\033[A", "Up"},
            {u"\033OB", "Down"},
            {u"\033[C", "Right"},
            {u"\033[D", "Left"},
            {u"\033[H", "Home"},
            {u"\033[F", "End"},
            {u"\033[Z", "BackTab"},
            {u"\033[1;5A", "Ctrl+Up"},
            {u"\033OP", "F1"},
            {u"\033[1;2S", "Shift+F4"},
            {u"\033[1~", "Home"},
            {u"\033[2~", "Insert"},
            {u"\033[3~", "Delete"},
            {u"\033[4~", "End"},
            {u"\033[5~", "PageUp"},
            {u"\033[6;3~", "Alt+PageDown"},
            {u"\033[15~", "F5"},
            {u"\033[21~", "F10"},
            {u"\033[24;8~", "Ctrl+Alt+Shift+F12"},
    };
    for (const Case& c : cases) {
        CAPTURE(c.key);
        InputDecoder decoder;

        CHECK(decoder.feed(c.units) == Events{key(c.key)});
        CHECK_FALSE(decoder.waitLimit());
        CHECK(decoder.takeDropped().empty());
    }
}

TEST_CASE("a sequence and a pair of units that are cut between two reads are read whole") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033").empty());
    CHECK(decoder.feed(u"[1;").empty());
    CHECK(decoder.waitLimit() == InputDecoder::kSequenceWait);
    CHECK(decoder.feed(u"5A") == Events{key("Ctrl+Up")});

    constexpr std::u16string_view kPair = u"😀";
    CHECK(decoder.feed(kPair.substr(0, 1)).empty());
    CHECK(decoder.feed(kPair.substr(1)) == Events{key("😀")});
}

TEST_CASE("an ESC with nothing behind it is Escape when nothing more comes") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033").empty());
    CHECK(decoder.waitLimit() == InputDecoder::kSequenceWait);
    CHECK(decoder.finish() == Events{key("Escape")});
    CHECK_FALSE(decoder.waitLimit());

    CHECK(decoder.feed(u"\033[").empty());
    CHECK(decoder.finish() == Events{key("Alt+[")});
}

TEST_CASE("a cut sequence is dropped, and the next key is read") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033[1;").empty());
    CHECK(decoder.finish().empty());
    CHECK(decoder.takeDropped().size() == 1);
    CHECK(decoder.feed(u"j") == Events{key("j")});

    CHECK(decoder.feed(u"\033[1;\033[B") == Events{key("Down")});
    CHECK(decoder.takeDropped().size() == 1);
}

TEST_CASE("a sequence that means nothing here is dropped as a whole, and the next key is read") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033[?1;2cj") == Events{key("j")});
    CHECK(decoder.takeDropped() == std::vector<std::string>{"ESC[?1;2c"});
    CHECK(decoder.takeDropped().empty());
}

TEST_CASE("a sequence that is too long is read to its end without becoming keys") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033[" + std::u16string(1000, u'1')).empty());
    CHECK(decoder.feed(u"~j") == Events{key("j")});
    CHECK(decoder.takeDropped().size() == 1);
}

TEST_CASE("what is pasted is text, also a line break and a sequence in it") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033[200~a\r\nb\rq\033[31m\033[20").empty());
    CHECK(decoder.waitLimit() == InputDecoder::kPasteWait);
    CHECK(decoder.feed(u"1~d") == Events{input::Paste{.text = "a\nb\nq\033[31m"}, key("d")});
    CHECK_FALSE(decoder.waitLimit());
}

TEST_CASE("a paste without its end mark is dropped after the silence, and keys are read again") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033[200~http://host.test/a").empty());
    CHECK(decoder.finish().empty());
    CHECK(decoder.takeDropped().size() == 1);
    CHECK(decoder.feed(u"q") == Events{key("q")});
}

TEST_CASE("a paste above the limit is dropped as a whole") {
    const auto paste = [](const std::u16string& text) {
        InputDecoder decoder;
        CHECK(decoder.feed(u"\033[200~").empty());
        CHECK(decoder.feed(text).empty());
        return decoder.feed(u"\033[201~");
    };
    const Events too_large{input::Paste{.too_large = true}};

    CHECK(paste(std::u16string(InputDecoder::kMaxPasteBytes, u'a')) ==
          Events{input::Paste{.text = std::string(InputDecoder::kMaxPasteBytes, 'a')}});
    CHECK(paste(std::u16string(InputDecoder::kMaxPasteBytes + 1, u'a')) == too_large);
    // Fewer units than the limit, but more bytes of UTF-8.
    CHECK(paste(std::u16string(InputDecoder::kMaxPasteBytes / 3 + 1, u'あ')) == too_large);
}

TEST_CASE("presses of the mouse buttons and turns of the wheel are read with their place") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033[<0;5;3M\033[<0;5;3m") == Events{input::Mouse{.kind = Kind::Left, .x = 4, .y = 2}});
    CHECK(decoder.feed(u"\033[<2;1;1M") == Events{input::Mouse{.kind = Kind::Right, .x = 0, .y = 0}});
    CHECK(decoder.feed(u"\033[<64;10;2M\033[<65;10;2M") ==
          Events{input::Mouse{.kind = Kind::WheelUp, .x = 9, .y = 1},
                 input::Mouse{.kind = Kind::WheelDown, .x = 9, .y = 1}});
    CHECK(decoder.takeDropped().empty());
}

TEST_CASE("a mouse report in the old form is not read as keys") {
    InputDecoder decoder;

    CHECK(decoder.feed(u"\033[M qqj") == Events{key("j")});
}

}  // namespace
}  // namespace dwso
