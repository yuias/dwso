// A fake stands for the clipboard; the real one is not touched.

#include "shell/windows/clipboard.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <variant>

namespace dwso {
namespace {

using std::chrono::milliseconds;

class FakeClipboard final : public ClipboardReader {
public:
    std::u16string content;
    milliseconds held_for{0};  // by another program
    milliseconds waited{0};
    bool is_open = false;

    bool open() override {
        is_open = waited >= held_for;
        return is_open;
    }
    std::u16string_view text() override { return content; }
    void close() override { is_open = false; }
    std::chrono::steady_clock::time_point now() override { return std::chrono::steady_clock::time_point(waited); }
    void wait(milliseconds time) override { waited += time; }
};

std::string textOf(const std::expected<UrlInput, ClipboardError>& input) {
    return std::get<PastedData>(input.value()).text;
}

TEST_CASE("The text of the clipboard is what a paste gets") {
    FakeClipboard clipboard;
    clipboard.content = u"https://example.com/\u65E5.zip";
    CHECK(textOf(readPaste(clipboard)) == "https://example.com/\u65E5.zip");
    CHECK_FALSE(clipboard.is_open);
}

TEST_CASE("A clipboard without text gives a paste of nothing") {
    FakeClipboard clipboard;
    CHECK(textOf(readPaste(clipboard)).empty());
}

TEST_CASE("A clipboard that another program lets go of in time is read") {
    FakeClipboard clipboard;
    clipboard.content = u"a";
    clipboard.held_for = milliseconds(30);
    CHECK(textOf(readPaste(clipboard)) == "a");
}

TEST_CASE("A clipboard that stays held is given up after 100 ms") {
    FakeClipboard clipboard;
    clipboard.held_for = milliseconds(1000);
    CHECK(readPaste(clipboard) == std::unexpected(ClipboardError::InUse));
    CHECK(clipboard.waited == milliseconds(100));
}

TEST_CASE("A text above 1 MiB in UTF-8 is refused") {
    FakeClipboard clipboard;
    // Three bytes each.
    clipboard.content = std::u16string(400'000, u'\u65E5');
    CHECK(readPaste(clipboard) == std::unexpected(ClipboardError::TooLarge));
    CHECK_FALSE(clipboard.is_open);
}

}  // namespace
}  // namespace dwso
