#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <catch2/catch_test_macros.hpp>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace {

#if defined(_WIN32)
// Creating a Screen switches the console to UTF-8 and turns on escape sequences, and FTXUI leaves it like that. The
// console belongs to whoever runs the tests.
class ConsoleRestorer {
public:
    ConsoleRestorer() : has_mode_(GetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), &mode_) != 0) {}
    ~ConsoleRestorer() {
        SetConsoleOutputCP(output_code_page_);
        SetConsoleCP(input_code_page_);
        if (has_mode_) SetConsoleMode(GetStdHandle(STD_OUTPUT_HANDLE), mode_);
    }
    ConsoleRestorer(const ConsoleRestorer&) = delete;
    ConsoleRestorer& operator=(const ConsoleRestorer&) = delete;

private:
    UINT output_code_page_ = GetConsoleOutputCP();
    UINT input_code_page_ = GetConsoleCP();
    DWORD mode_ = 0;
    bool has_mode_;
};
#endif

}  // namespace

TEST_CASE("FTXUI draws Japanese text two columns wide for each character") {
#if defined(_WIN32)
    const ConsoleRestorer restore_console;
#endif
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(16), ftxui::Dimension::Fixed(1));

    ftxui::Render(screen, ftxui::hbox({ftxui::text("ダウンロード中"), ftxui::text("|")}));

    CHECK(ftxui::string_width("ダウンロード中") == 14);
    CHECK(screen.CellAt(0, 0).character == "ダ");
    CHECK(screen.CellAt(1, 0).character.empty());  // the second column of the character before it
    CHECK(screen.CellAt(12, 0).character == "中");
    CHECK(screen.CellAt(14, 0).character == "|");
}
