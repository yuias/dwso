// The trial program of the text field and of the look. It opens a window with a few fields. With --png it shows no
// window, and draws one sheet with the states of the field; with --shots it draws the states of the main window from
// the data of the mock, each named like the picture of the mock that it is compared with.

#include <windows.h>
#include <objbase.h>
#include <wil/resource.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "contract/event.h"
#include "contract/notice.h"
#include "shell/windows/d2d_canvas.h"
#include "shell/windows/dwrite_text.h"
#include "shell/windows/window.h"
#include "support/fields_screen.h"
#include "support/mock_data.h"
#include "ui/look.h"
#include "ui/main_window.h"
#include "ui/screen.h"
#include "ui/text_field.h"

namespace dwso {
namespace {

constexpr float kMargin = 12;
constexpr float kLabelWidth = 96;
constexpr float kFieldWidth = 300;
constexpr float kNarrowFieldWidth = 160;
constexpr float kWindowNarrowFieldWidth = 80;
constexpr float kFieldHeight = 28;
constexpr float kRowHeight = 36;
// The default window, which the pages of the mock have the size of, and the scale of their pictures.
constexpr float kShotWidth = 1120;
constexpr float kShotHeight = 700;
constexpr float kShotDpi = 192;
// --surface and --muted of the mock.
constexpr Color kSheetColor{.r = 0x1C / 255.0F, .g = 0x1C / 255.0F, .b = 0x1C / 255.0F};
constexpr Color kLabelColor{.r = 0xAB / 255.0F, .g = 0xAB / 255.0F, .b = 0xAB / 255.0F};
// Family, skin tone, heart, keycap, two flags and two faces.
constexpr std::string_view kEmoji =
        "\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466 \U0001F44D\U0001F3FD \u2764\uFE0F "
        "1\uFE0F\u20E3 \U0001F1EF\U0001F1F5\U0001F1FA\U0001F1F8 \U0001F600\U0001F601";

struct Options {
    std::filesystem::path png;    // the sheet of the field
    std::filesystem::path shots;  // the directory of the states of the main window
    float dpi = 96;
    Renderer renderer = Renderer::Software;
};

std::optional<Options> parseOptions(std::span<wchar_t*> arguments) {
    Options options;
    bool has_dpi = false;
    for (size_t i = 0; i < arguments.size(); ++i) {
        const std::wstring_view argument = arguments[i];
        if (argument == L"--gpu") {
            options.renderer = Renderer::Hardware;
        } else if (argument == L"--png" && i + 1 < arguments.size()) {
            options.png = arguments[++i];
        } else if (argument == L"--shots" && i + 1 < arguments.size()) {
            options.shots = arguments[++i];
        } else if (argument == L"--dpi" && i + 1 < arguments.size()) {
            wchar_t* end = nullptr;
            const long dpi = std::wcstol(arguments[++i], &end, 10);
            // Windows scales from 96 up, to at most 500 percent.
            if (*end != L'\0' || dpi < 96 || dpi > 480) return std::nullopt;
            options.dpi = static_cast<float>(dpi);
            has_dpi = true;
        } else {
            return std::nullopt;
        }
    }
    // A window takes the scaling of its monitor.
    if (has_dpi && options.png.empty() && options.shots.empty()) return std::nullopt;
    // The pictures that are compared are drawn by software.
    if (!options.shots.empty() && (!options.png.empty() || options.renderer != Renderer::Software)) return std::nullopt;
    if (!options.shots.empty() && !has_dpi) options.dpi = kShotDpi;
    return options;
}

// What is drawn into a picture has no clipboard, no input method and nobody to tell anything.
class PictureHost final : public WindowHost {
public:
    explicit PictureHost(TextSystem& text) : text_(text) {}

    TextSystem& textSystem() override { return text_; }
    std::chrono::steady_clock::time_point now() override { return {}; }
    // Without blinking, the caret of a focused field is always in the picture.
    std::optional<std::chrono::milliseconds> caretBlinkInterval() override { return std::nullopt; }
    std::optional<std::string> readClipboard() override { return std::nullopt; }
    bool writeClipboard(std::string_view /*text*/) override { return false; }
    void requestRedraw() override {}
    void finishComposition(CompositionEnd /*how*/) override {}
    void send(Intent /*intent*/) override {}
    std::expected<UrlInput, ClipboardError> readUrls() override { return UrlInput{}; }
    void closeWindow() override {}

private:
    TextSystem& text_;
};

void writeSheet(const Options& options) {
    DWriteTextSystem text;
    PictureHost host(text);

    // A deque, because the fields stay where they are when one is added.
    std::deque<std::pair<std::string_view, TextField>> rows;
    const auto add = [&](std::string_view label, float width = kFieldWidth) -> TextField& {
        const float y = kMargin + kRowHeight * static_cast<float>(rows.size());
        TextField& field = rows.emplace_back(label, host).second;
        field.setBounds({.x = kMargin + kLabelWidth, .y = y, .width = width, .height = kFieldHeight});
        return field;
    };

    add("placeholder").setPlaceholder("URL を入力 (gjpqy)");
    add("text").setText("archive.tar.gz の保存先 (gjpqy)");

    TextField& hover = add("hover");
    hover.setText("https://example.com/");
    hover.setHovered(true);

    TextField& focus = add("focus");
    focus.setText("https://example.com/");
    focus.setFocused(true);
    focus.select(8, 8);

    TextField& selection = add("selection");
    constexpr std::string_view kBeforeSelection = "Move ";
    constexpr std::string_view kSelected = "日本語の file";
    selection.setText(std::string(kBeforeSelection) + std::string(kSelected) + " to here");
    selection.setFocused(true);
    selection.select(kBeforeSelection.size(), kBeforeSelection.size() + kSelected.size());

    // Three clauses, the second one the target of the conversion.
    TextField& composition = add("composition");
    constexpr std::string_view kCommitted = "検索: ";
    composition.setText(kCommitted);
    composition.setFocused(true);
    composition.select(kCommitted.size(), kCommitted.size());
    constexpr std::string_view kFirst = "今日は";
    constexpr std::string_view kTarget = "良い";
    constexpr std::string_view kLast = "天気です";
    const size_t target_begin = kFirst.size();
    const size_t target_end = target_begin + kTarget.size();
    composition.updateComposition(
            {.text = std::string(kFirst) + std::string(kTarget) + std::string(kLast),
             .runs = {{.begin = 0, .end = target_begin, .kind = RunKind::Converted},
                      {.begin = target_begin, .end = target_end, .kind = RunKind::TargetConverted},
                      {.begin = target_end, .end = target_end + kLast.size(), .kind = RunKind::Converted}},
             .caret = target_begin});

    TextField& scrolled = add("scrolled", kNarrowFieldWidth);
    constexpr std::string_view kLong = "/downloads/画像/日本語のとても長いファイル名 2026.tar.zst";
    scrolled.setText(kLong);
    scrolled.setFocused(true);
    scrolled.select(kLong.size(), kLong.size());

    add("emoji").setText(kEmoji);

    TextField& disabled = add("disabled");
    disabled.setText("archive.tar.gz の保存先 (gjpqy)");
    disabled.setEnabled(false);

    const float width = 2 * kMargin + kLabelWidth + kFieldWidth;
    const float height = 2 * kMargin + kRowHeight * static_cast<float>(rows.size()) - (kRowHeight - kFieldHeight);
    const auto pixels = [&](float length) { return static_cast<UINT>(std::lround(length * options.dpi / 96)); };

    D2DCanvas canvas(options.renderer);
    const wil::com_ptr<ID2D1Bitmap1> bitmap = canvas.createBitmap(pixels(width), pixels(height));
    canvas.beginDraw(bitmap.get(), options.dpi, kSheetColor);
    const Look look = makeLook(Gui{}, true);
    float y = kMargin;
    for (const auto& [label, field] : rows) {
        const std::unique_ptr<TextLayout> layout = text.createLayout(label, TextStyle{});
        canvas.drawText(*layout, {.x = kMargin, .y = y + (kFieldHeight - layout->height()) / 2}, kLabelColor);
        field.draw(canvas, look);
        y += kRowHeight;
    }
    canvas.endDraw();
    writePng(options.png, pixels(width), pixels(height), canvas.readPixels(bitmap.get()));
}

// A state of the main window that the index of the mock names and that the program has.
struct Shot {
    enum class View { Folder, History, Empty };
    enum class Drag { None, Row, List };

    std::string_view state{};  // of the name after the theme; empty for the default state
    bool compact = false;
    View view = View::Folder;
    bool details = true;
    bool log = true;
    Drag drag = Drag::None;
    std::optional<Notice> notice{};
};

// Brings a new main window into the state by what a user and the core can do, and writes its picture.
void writeShot(const Shot& shot, bool dark, const Options& options, DWriteTextSystem& text, D2DCanvas& canvas) {
    const auto pixels = [&](float length) { return static_cast<UINT>(std::lround(length * options.dpi / 96)); };
    const wil::com_ptr<ID2D1Bitmap1> bitmap = canvas.createBitmap(pixels(kShotWidth), pixels(kShotHeight));
    PictureHost host(text);
    MainWindow window(host, dark);
    const auto draw = [&] {
        canvas.beginDraw(bitmap.get(), options.dpi, kSheetColor);
        window.draw(canvas, {.x = 0, .y = 0, .width = kShotWidth, .height = kShotHeight});
        canvas.endDraw();
    };
    const auto centreOf = [&](const ElementId& id) {
        const Element* const element = findElement(window.elements(), id);
        if (element == nullptr) throw std::runtime_error(std::format("no element {} {}", id.kind, id.key));
        return Point{.x = element->rect.x + element->rect.width / 2, .y = element->rect.y + element->rect.height / 2};
    };
    const auto click = [&](const ElementId& id) {
        const Point at = centreOf(id);
        window.pointerDown(Button::Left, {.position = at, .shift = false, .click_count = 1});
        window.pointerUp(Button::Left, at);
        draw();
    };

    Snapshot snapshot = shot.view == Shot::View::Empty ? emptyMockSnapshot() : mockSnapshot();
    snapshot.gui.theme = dark ? "dark" : "light";
    snapshot.gui.density = shot.compact ? "compact" : "comfortable";
    // The fonts of the mock, whatever the message font of this machine is.
    snapshot.gui.font_family = "Segoe UI";
    snapshot.gui.log_font_family = "Consolas";
    // The row that the page draws selected: the one with the error, and in History the first.
    std::optional<Row> focused;
    if (shot.view == Shot::View::Folder) focused = snapshot.folders.front().rows.back();
    if (shot.view == Shot::View::History) focused = snapshot.history.front();
    if (focused) snapshot.focused = mockFocus(*focused);
    const std::string first_folder = snapshot.folders.front().id;
    const std::string second_folder = snapshot.folders[1].id;
    window.onEvent(ui_event::SnapshotChanged{.snapshot = std::make_shared<const Snapshot>(std::move(snapshot))});
    draw();

    if (shot.view == Shot::View::Folder) click({.kind = "folder", .key = first_folder});
    if (shot.view == Shot::View::History) click({.kind = "history"});
    if (focused) click({.kind = "row", .key = focused->id.text()});
    if (!shot.details) click({.kind = "close", .key = "details"});
    if (!shot.log) click({.kind = "close", .key = "log"});
    if (shot.drag == Shot::Drag::Row) window.dragOver(centreOf({.kind = "folder", .key = second_folder}));
    // Any row is a place of the list.
    if (shot.drag == Shot::Drag::List) window.dragOver(centreOf({.kind = "row", .key = focused->id.text()}));
    if (shot.notice) window.onEvent(ui_event::Noticed{.notice = *shot.notice});
    window.pointerLeave();
    // A second frame, because the log takes its place from the one before.
    draw();
    draw();

    std::string name = std::format("main__theme-{}", dark ? "dark" : "light");
    if (!shot.state.empty()) name += std::format("_{}", shot.state);
    writePng(options.shots / (name + ".png"), pixels(kShotWidth), pixels(kShotHeight), canvas.readPixels(bitmap.get()));
}

void writeShots(const Options& options) {
    const std::array<Shot, 11> shots{
            Shot{},
            {.state = "density-compact", .compact = true},
            {.state = "view-history", .view = Shot::View::History},
            {.state = "view-empty", .view = Shot::View::Empty},
            {.state = "lower-details", .log = false},
            {.state = "lower-log", .details = false},
            {.state = "lower-hidden", .details = false, .log = false},
            {.state = "drag-row", .drag = Shot::Drag::Row},
            {.state = "drag-list", .drag = Shot::Drag::List},
            {.state = "notice-info", .notice = notice::Added{.folder = "Movies", .summary = {.added = 2}}},
            {.state = "notice-error", .notice = notice::Skipped{.count = 2}}};
    std::filesystem::create_directories(options.shots);
    DWriteTextSystem text;
    D2DCanvas canvas(Renderer::Software);
    for (const Shot& shot : shots) {
        for (const bool dark : {true, false}) writeShot(shot, dark, options, text, canvas);
    }
}

// Returns when the window has been closed.
void runUntilClosed(const Window& window) {
    MSG message{};
    while (window.hwnd() != nullptr && ::GetMessageW(&message, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&message);
        ::DispatchMessageW(&message);
    }
    if (!window.failure().empty()) throw std::runtime_error(window.failure());
}

void runFields(Renderer renderer) {
    constexpr int kRows = 4;
    Window window(L"dwso UI trial",
                  {.cx = static_cast<LONG>(2 * kMargin + kFieldWidth),
                   .cy = static_cast<LONG>(2 * kMargin + kRowHeight * kRows - (kRowHeight - kFieldHeight))},
                  renderer);
    FieldsScreen screen(window);

    int rows = 0;
    const auto add = [&](float width = kFieldWidth) -> TextField& {
        const float y = kMargin + kRowHeight * static_cast<float>(rows++);
        return screen.add({.x = kMargin, .y = y, .width = width, .height = kFieldHeight});
    };
    add().setPlaceholder("URL を入力");
    add(kWindowNarrowFieldWidth);
    add().setText(kEmoji);
    TextField& disabled = add();
    disabled.setText("archive.tar.gz の保存先");
    disabled.setEnabled(false);

    window.attach(screen);
    window.drawNow();
    ::ShowWindow(window.hwnd(), SW_SHOWDEFAULT);
    runUntilClosed(window);
}

}  // namespace
}  // namespace dwso

int wmain(int argc, wchar_t* argv[]) {
    const std::optional<dwso::Options> options =
            dwso::parseOptions(std::span(argv, static_cast<size_t>(argc)).subspan(1));
    if (!options) {
        std::println(stderr,
                     "usage: dwso_ui_trial [--png <file> [--dpi <96 to 480>]] [--gpu]\n"
                     "       dwso_ui_trial --shots <directory> [--dpi <96 to 480>]");
        return 2;
    }
    try {
        // Declared first, so that it outlives every COM object. WIC needs it.
        const auto com = wil::CoInitializeEx(COINIT_APARTMENTTHREADED);
        if (!options->shots.empty()) {
            dwso::writeShots(*options);
        } else if (!options->png.empty()) {
            dwso::writeSheet(*options);
        } else {
            dwso::runFields(options->renderer);
        }
    } catch (const std::exception& error) {
        std::println(stderr, "{}", error.what());
        return 1;
    }
    return 0;
}
