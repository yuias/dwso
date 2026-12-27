// The trial program of the text field. It opens a window with a few fields. With --png it shows no window, and draws
// one sheet with the states of the field.

#include <windows.h>
#include <objbase.h>
#include <wil/resource.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "shell/windows/d2d_canvas.h"
#include "shell/windows/dwrite_text.h"
#include "shell/windows/input_method.h"
#include "shell/windows/window.h"
#include "ui/field_host.h"
#include "ui/look.h"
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
// --surface and --muted of the mock.
constexpr Color kSheetColor{.r = 0x1C / 255.0F, .g = 0x1C / 255.0F, .b = 0x1C / 255.0F};
constexpr Color kLabelColor{.r = 0xAB / 255.0F, .g = 0xAB / 255.0F, .b = 0xAB / 255.0F};
// Family, skin tone, heart, keycap, two flags and two faces.
constexpr std::string_view kEmoji =
        "\U0001F468\u200D\U0001F469\u200D\U0001F467\u200D\U0001F466 \U0001F44D\U0001F3FD \u2764\uFE0F "
        "1\uFE0F\u20E3 \U0001F1EF\U0001F1F5\U0001F1FA\U0001F1F8 \U0001F600\U0001F601";

struct Options {
    std::filesystem::path png;  // empty for the window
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
    if (has_dpi && options.png.empty()) return std::nullopt;
    return options;
}

// The fields of a picture have no clipboard and no input method.
class SheetHost final : public FieldHost {
public:
    explicit SheetHost(TextSystem& text) : text_(text) {}

    TextSystem& textSystem() override { return text_; }
    std::chrono::steady_clock::time_point now() override { return {}; }
    // Without blinking, the caret of a focused field is always in the picture.
    std::optional<std::chrono::milliseconds> caretBlinkInterval() override { return std::nullopt; }
    std::optional<std::string> readClipboard() override { return std::nullopt; }
    bool writeClipboard(std::string_view /*text*/) override { return false; }
    void requestRedraw() override {}
    void finishComposition(CompositionEnd /*how*/) override {}

private:
    TextSystem& text_;
};

void writeSheet(const Options& options) {
    DWriteTextSystem text;
    SheetHost host(text);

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

// Returns when the window has been closed.
void runWindow(Renderer renderer) {
    constexpr int kRows = 4;
    Window window(L"dwso UI trial", 2 * kMargin + kFieldWidth,
                  2 * kMargin + kRowHeight * kRows - (kRowHeight - kFieldHeight), renderer,
                  [](HWND handle) { return std::make_unique<ImmInputContext>(handle); });

    int rows = 0;
    const auto add = [&](float width = kFieldWidth) -> TextField& {
        TextField& field = window.addField();
        const float y = kMargin + kRowHeight * static_cast<float>(rows++);
        field.setBounds({.x = kMargin, .y = y, .width = width, .height = kFieldHeight});
        return field;
    };
    add().setPlaceholder("URL を入力");
    add(kWindowNarrowFieldWidth);
    add().setText(kEmoji);
    TextField& disabled = add();
    disabled.setText("archive.tar.gz の保存先");
    disabled.setEnabled(false);

    ::ShowWindow(window.hwnd(), SW_SHOWDEFAULT);
    MSG message{};
    while (window.hwnd() != nullptr && ::GetMessageW(&message, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&message);
        ::DispatchMessageW(&message);
    }
}

}  // namespace
}  // namespace dwso

int wmain(int argc, wchar_t* argv[]) {
    const std::optional<dwso::Options> options =
            dwso::parseOptions(std::span(argv, static_cast<size_t>(argc)).subspan(1));
    if (!options) {
        std::println(stderr, "usage: dwso_ui_trial [--png <file> [--dpi <96 to 480>]] [--gpu]");
        return 2;
    }
    try {
        // Declared first, so that it outlives every COM object. WIC needs it.
        const auto com = wil::CoInitializeEx(COINIT_APARTMENTTHREADED);
        if (options->png.empty()) {
            dwso::runWindow(options->renderer);
        } else {
            dwso::writeSheet(*options);
        }
    } catch (const std::exception& error) {
        std::println(stderr, "{}", error.what());
        return 1;
    }
    return 0;
}
