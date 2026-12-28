// The trial program of the window. It opens the main window with the made-up data of the mock, and with --field a
// window with a few text fields. With --png it shows no window, and draws one sheet with the states of the field; with
// --shots it draws the states of the main window, each named like the picture of the mock that it is compared with.
// With --icon it writes the icon file of the programs, apps/dwso.ico.

#include <windows.h>
#include <objbase.h>
#include <wil/resource.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <deque>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "contract/event.h"
#include "contract/intent.h"
#include "contract/notice.h"
#include "contract/refusal.h"
#include "shell/windows/clipboard.h"
#include "shell/windows/d2d_canvas.h"
#include "shell/windows/dwrite_text.h"
#include "shell/windows/icon.h"
#include "shell/windows/system_look.h"
#include "shell/windows/window.h"
#include "support/fields_screen.h"
#include "support/mock_data.h"
#include "ui/look.h"
#include "ui/look_icons.h"
#include "ui/look_tokens.h"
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
    std::filesystem::path icon;   // the icon file of the programs
    float dpi = 96;
    Renderer renderer = Renderer::Software;
    bool field = false;  // the window of text fields instead of the main window
};

std::optional<Options> parseOptions(std::span<wchar_t*> arguments) {
    Options options;
    bool has_dpi = false;
    for (size_t i = 0; i < arguments.size(); ++i) {
        const std::wstring_view argument = arguments[i];
        if (argument == L"--gpu") {
            options.renderer = Renderer::Hardware;
        } else if (argument == L"--field") {
            options.field = true;
        } else if (argument == L"--png" && i + 1 < arguments.size()) {
            options.png = arguments[++i];
        } else if (argument == L"--shots" && i + 1 < arguments.size()) {
            options.shots = arguments[++i];
        } else if (argument == L"--icon" && i + 1 < arguments.size()) {
            options.icon = arguments[++i];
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
    // The file is the same whatever is asked, so it takes no other option.
    if (!options.icon.empty() && arguments.size() != 2) return std::nullopt;
    // A window takes the scaling of its monitor.
    if (has_dpi && options.png.empty() && options.shots.empty()) return std::nullopt;
    // Only a window can be one of fields.
    if (options.field && (!options.png.empty() || !options.shots.empty())) return std::nullopt;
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
    std::expected<void, std::string> checkDrawing(Drawing /*drawing*/) override { return {}; }
    std::expected<void, std::string> setDrawing(Drawing /*drawing*/) override { return {}; }
    void closeWindow() override {}
    void setTray(std::optional<TrayContent> /*content*/) override {}
    bool trayReady() override { return false; }
    void hideWindow() override {}
    void showWindow() override {}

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
    // The menus of the bar, in their order, then those of a right click.
    enum class Popup { File, Edit, View, Run, Help, Row, Folder, History };
    enum class Dialog {
        Add,
        AddRange,
        Preview,
        PreviewLoading,
        PreviewFailed,
        Edit,
        EditMany,
        Delete,
        DeleteAll,
        Shortcuts,
        About,
        CloseAsk
    };

    std::string_view state{};  // of the name after the theme; empty for the default state
    bool compact = false;
    // Of the page of the settings, over the main window in its default state.
    enum class Settings { General, Downloads, Refused, Scripts, Folders, DeleteFolder, Appearance };
    std::optional<Settings> settings{};
    View view = View::Folder;
    bool details = true;
    bool log = true;
    Drag drag = Drag::None;
    std::optional<Notice> notice{};
    std::optional<Popup> menu{};
    std::optional<Dialog> dialog{};
};

// Where the page puts its menus of a right click.
constexpr Point kRowMenuAt{.x = 312, .y = 351};
constexpr Point kFolderMenuAt{.x = 64, .y = 135};
// The page puts this one below the row of History, where a right click cannot open it.
constexpr Point kHistoryMenuAt{.x = 64, .y = 225};

// What the page types into the Add dialog and shows of its preview.
constexpr std::string_view kAddUrl = "https://cdn.example.com/files/archive-2026.zip";
constexpr std::string_view kRangeUrl = "https://cdn.example.com/files/part[1-10].zip";
constexpr std::string_view kPreviewUrl =
        "https://download.example.com/releases/2025/11/stable/windows/x64/installer/"
        "Blender-4.5.2-windows-x64.msi?session=9f3b2c71d0a4";

// Brings a new main window into the state by what a user and the core can do, and writes its picture.
void writeShot(const Shot& shot, bool dark, const Options& options, DWriteTextSystem& text, D2DCanvas& canvas) {
    const auto pixels = [&](float length) { return static_cast<UINT>(std::lround(length * options.dpi / 96)); };
    const wil::com_ptr<ID2D1Bitmap1> bitmap = canvas.createBitmap(pixels(kShotWidth), pixels(kShotHeight));
    PictureHost host(text);
    // What the page shows in About.
    MainWindow window(host, dark, {.version = "0.1.3 (3f9c2ab)", .pipe = R"(\\.\pipe\dwso-8c41a07de3b295f6)"});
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
    const auto click = [&](const ElementId& id, bool ctrl = false) {
        const Point at = centreOf(id);
        window.pointerDown(Button::Left, {.position = at, .shift = false, .click_count = 1, .ctrl = ctrl});
        window.pointerUp(Button::Left, at);
        draw();
    };

    Snapshot snapshot = shot.view == Shot::View::Empty ? emptyMockSnapshot() : mockSnapshot();
    snapshot.gui.theme = dark ? "dark" : "light";
    snapshot.gui.density = shot.compact ? "compact" : "comfortable";
    // The fonts of the mock, whatever the message font of this machine is.
    snapshot.gui.font_family = "Segoe UI";
    snapshot.gui.log_font_family = "Consolas";
    // The page shows the question before quitting, which this setting asks.
    if (shot.dialog == Shot::Dialog::CloseAsk) snapshot.gui.on_close = "ask";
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
    if (shot.menu && *shot.menu <= Shot::Popup::Help) {
        click({.kind = "menu-bar", .key = std::to_string(static_cast<int>(*shot.menu))});
    } else if (shot.menu) {
        Point at = kRowMenuAt;
        if (*shot.menu == Shot::Popup::Folder) at = kFolderMenuAt;
        if (*shot.menu == Shot::Popup::History) at = kHistoryMenuAt;
        window.pointerDown(Button::Right, {.position = at, .shift = false, .click_count = 1});
        window.pointerUp(Button::Right, at);
        draw();
    }
    // The page shows the submenu of the row menu open.
    if (shot.menu == Shot::Popup::Row) {
        window.pointerMove(centreOf({.kind = "menu", .key = "4"}));
        draw();
    }
    const auto press = [&](Key key, bool ctrl = false) {
        window.keyDown({.key = key, .shift = false, .ctrl = ctrl, .alt = false});
        draw();
    };
    const auto openAdd = [&](std::string_view url) {
        press(Key::N, true);
        if (window.focusedField() == nullptr) throw std::runtime_error("the Add dialog has no field");
        window.focusedField()->insertText(url);
        draw();
    };
    // The three rows that the page selects for a dialog of several, ending on the one whose details it shows.
    const auto selectThree = [&] {
        const std::vector<Row> rows = mockSnapshot().folders.front().rows;
        click({.kind = "row", .key = rows[4].id.text()});
        click({.kind = "row", .key = rows[5].id.text()}, true);
        click({.kind = "row", .key = rows[6].id.text()}, true);
    };
    if (shot.dialog == Shot::Dialog::Add) {
        openAdd(kAddUrl);
    } else if (shot.dialog == Shot::Dialog::AddRange) {
        openAdd(kRangeUrl);
    } else if (shot.dialog == Shot::Dialog::Preview || shot.dialog == Shot::Dialog::PreviewLoading ||
               shot.dialog == Shot::Dialog::PreviewFailed) {
        openAdd(kPreviewUrl);
        press(Key::Enter);
        // The number of the first request of a window.
        if (shot.dialog == Shot::Dialog::Preview) {
            window.onEvent(ui_event::Previewed{
                    .request = 1,
                    .result = PreviewInfo{.status = 200,
                                          .size = static_cast<uint64_t>(std::llround(312.40 * 1024 * 1024)),
                                          .resume_supported = true,
                                          .last_modified = "Tue, 04 Nov 2025 09:12:45 GMT",
                                          .etag = "\"5f3a-61c2b9d0e4f10\""}});
        } else if (shot.dialog == Shot::Dialog::PreviewFailed) {
            window.onEvent(ui_event::Previewed{.request = 1, .result = std::unexpected("refused")});
        }
    } else if (shot.dialog == Shot::Dialog::Edit) {
        press(Key::F2);
    } else if (shot.dialog == Shot::Dialog::EditMany) {
        selectThree();
        press(Key::F2);
    } else if (shot.dialog == Shot::Dialog::Delete) {
        selectThree();
        window.keyDown({.key = Key::Delete, .shift = false, .ctrl = false, .alt = false});
    } else if (shot.dialog == Shot::Dialog::DeleteAll) {
        const Point at = centreOf({.kind = "folder", .key = first_folder});
        window.pointerDown(Button::Right, {.position = at, .shift = false, .click_count = 1});
        window.pointerUp(Button::Right, at);
        draw();
        click({.kind = "menu", .key = "5"});
    } else if (shot.dialog == Shot::Dialog::Shortcuts) {
        window.keyDown({.key = Key::F1, .shift = false, .ctrl = false, .alt = false});
    } else if (shot.dialog == Shot::Dialog::About) {
        click({.kind = "menu-bar", .key = "4"});
        click({.kind = "menu", .key = "1"});
    } else if (shot.dialog == Shot::Dialog::CloseAsk) {
        window.requestClose();
    }
    if (shot.settings) {
        press(Key::Comma, true);
        Config config = mockConfig();
        config.gui.density = shot.compact ? "compact" : "comfortable";
        window.onEvent(ui_event::SettingsRead{.config = std::move(config), .script_files = mockScriptFiles()});
        draw();
        if (shot.settings == Shot::Settings::Downloads || shot.settings == Shot::Settings::Refused) {
            click({.kind = "tab", .key = "1"});
        }
        if (shot.settings == Shot::Settings::Scripts) click({.kind = "tab", .key = "2"});
        // The page shows the default folder, and asks about Music.
        if (shot.settings == Shot::Settings::Folders) {
            click({.kind = "tab", .key = "3"});
            click({.kind = "folder-row", .key = "k3"});
        }
        if (shot.settings == Shot::Settings::DeleteFolder) {
            click({.kind = "tab", .key = "3"});
            click({.kind = "folder-row", .key = "k2"});
            click({.kind = "folder-delete"});
        }
        if (shot.settings == Shot::Settings::Appearance) click({.kind = "tab", .key = "4"});
        // The core refuses the number that was typed.
        if (shot.settings == Shot::Settings::Refused) {
            click({.kind = "setting", .key = "max-active-folders"});
            if (window.focusedField() == nullptr) throw std::runtime_error("the box of the limit has no focus");
            window.focusedField()->insertText("2");
            draw();
            click({.kind = "button", .key = "2"});
            window.onEvent(ui_event::SettingsApplied{
                    .request = 1,
                    .refusal = SettingsRefusal{
                            .refusal = {.kind = Refusal::Kind::Validation,
                                        .detail = "concurrent download constraint violated: (max per folder: 3 x max "
                                                  "active folders: 2) = 6 > max concurrent downloads: 3"},
                            .target = AppSettingsField::MaxActiveFolders}});
            draw();
        }
    }
    window.pointerLeave();
    // A second frame, because the log takes its place from the one before.
    draw();
    draw();

    std::string name = std::format("{}__theme-{}", shot.settings ? "settings" : "main", dark ? "dark" : "light");
    if (!shot.state.empty()) name += std::format("_{}", shot.state);
    writePng(options.shots / (name + ".png"), pixels(kShotWidth), pixels(kShotHeight), canvas.readPixels(bitmap.get()));
}

void writeShots(const Options& options) {
    const std::array<Shot, 39> shots{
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
            {.state = "notice-error", .notice = notice::Skipped{.count = 2}},
            {.state = "menu-file", .menu = Shot::Popup::File},
            {.state = "menu-edit", .menu = Shot::Popup::Edit},
            {.state = "menu-view", .menu = Shot::Popup::View},
            {.state = "menu-run", .menu = Shot::Popup::Run},
            {.state = "menu-help", .menu = Shot::Popup::Help},
            {.state = "menu-row", .menu = Shot::Popup::Row},
            {.state = "menu-folder", .menu = Shot::Popup::Folder},
            {.state = "menu-history", .menu = Shot::Popup::History},
            {.state = "dialog-add", .dialog = Shot::Dialog::Add},
            {.state = "dialog-add-range", .dialog = Shot::Dialog::AddRange},
            {.state = "dialog-preview", .dialog = Shot::Dialog::Preview},
            {.state = "dialog-preview-loading", .dialog = Shot::Dialog::PreviewLoading},
            {.state = "dialog-preview-failed", .dialog = Shot::Dialog::PreviewFailed},
            {.state = "dialog-edit", .dialog = Shot::Dialog::Edit},
            {.state = "dialog-edit-many", .dialog = Shot::Dialog::EditMany},
            {.state = "dialog-delete", .dialog = Shot::Dialog::Delete},
            {.state = "dialog-delete-folder-tasks", .dialog = Shot::Dialog::DeleteAll},
            {.state = "dialog-close-ask", .dialog = Shot::Dialog::CloseAsk},
            {.state = "dialog-shortcuts", .dialog = Shot::Dialog::Shortcuts},
            {.state = "dialog-about", .dialog = Shot::Dialog::About},
            {.settings = Shot::Settings::General},
            {.state = "density-compact", .compact = true, .settings = Shot::Settings::General},
            {.state = "tab-downloads", .settings = Shot::Settings::Downloads},
            {.state = "tab-scripts", .settings = Shot::Settings::Scripts},
            {.state = "tab-folders", .settings = Shot::Settings::Folders},
            {.state = "tab-folders_state-delete-folder", .settings = Shot::Settings::DeleteFolder},
            {.state = "tab-appearance", .settings = Shot::Settings::Appearance},
            {.state = "tab-downloads_state-error", .settings = Shot::Settings::Refused}};
    std::filesystem::create_directories(options.shots);
    DWriteTextSystem text;
    D2DCanvas canvas(Renderer::Software);
    for (const Shot& shot : shots) {
        for (const bool dark : {true, false}) writeShot(shot, dark, options, text, canvas);
    }
}

// Those of apps/dwso.ico, which Windows takes a program's icon from at its scalings.
constexpr std::array kIconSizes{16, 20, 24, 32, 40, 48, 64, 256};

// The header of an .ico file and the entry of one picture in it, which no header of Windows declares.
struct IconHeader {
    uint16_t reserved = 0;
    uint16_t type = 1;  // icons
    uint16_t count = 0;
};

struct IconEntry {
    uint8_t width = 0;  // 0 stands for 256
    uint8_t height = 0;
    uint8_t colours = 0;
    uint8_t reserved = 0;
    uint16_t planes = 1;
    uint16_t bits = 32;
    uint32_t size = 0;
    uint32_t offset = 0;
};

template <typename T>
void appendBytes(std::string& bytes, const T& value) {
    bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));
}

// A picture of an .ico file as a bitmap: the header, whose height counts the mask too, then the pixels and the mask,
// both from the bottom. A set bit of the mask is a transparent pixel, and each of its rows fills 32 bits.
std::string iconBitmap(int side, std::span<const uint32_t> pixels) {
    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = side;
    header.biHeight = 2 * side;
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    std::string bytes;
    appendBytes(bytes, header);

    const auto length = static_cast<size_t>(side);
    std::string mask;
    for (size_t row = length; row-- > 0;) {
        std::string bits((length + 31) / 32 * 4, '\0');
        for (size_t column = 0; column < length; ++column) {
            const uint32_t pixel = pixels[row * length + column];
            appendBytes(bytes, pixel);
            if (pixel >> 24 == 0) {
                const auto set = static_cast<unsigned char>(bits[column / 8]) | (0x80U >> (column % 8));
                bits[column / 8] = static_cast<char>(set);
            }
        }
        mask += bits;
    }
    return bytes + mask;
}

// The symbol that the window has in the title bar and the taskbar, in the accent colour of the light theme.
void writeIcon(const std::filesystem::path& file) {
    D2DCanvas canvas(Renderer::Software);
    std::vector<std::string> pictures;
    for (const int side : kIconSizes) {
        std::vector<uint32_t> pixels = iconPixels(canvas, IconName::Downloading, tokens::kLight.accent, side);
        if (pixels.empty()) throw std::runtime_error("the icon cannot be drawn");
        if (side < 256) {
            pictures.push_back(iconBitmap(side, pixels));
            continue;
        }
        // As a bitmap this one would make most of the file. writePng writes into a file only, so the target holds the
        // picture until the icon replaces it.
        const auto length = static_cast<UINT>(side);
        writePng(file, length, length, std::move(pixels));
        std::ifstream png(file, std::ios::binary);
        pictures.emplace_back(std::istreambuf_iterator<char>(png), std::istreambuf_iterator<char>());
    }

    std::string bytes;
    appendBytes(bytes, IconHeader{.count = static_cast<uint16_t>(kIconSizes.size())});
    size_t offset = sizeof(IconHeader) + kIconSizes.size() * sizeof(IconEntry);
    for (size_t i = 0; i < pictures.size(); ++i) {
        const auto side = static_cast<uint8_t>(kIconSizes[i]);
        appendBytes(bytes, IconEntry{.width = side,
                                     .height = side,
                                     .size = static_cast<uint32_t>(pictures[i].size()),
                                     .offset = static_cast<uint32_t>(offset)});
        offset += pictures[i].size();
    }
    for (const std::string& picture : pictures) bytes += picture;

    std::ofstream out(file, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    if (!out) throw std::runtime_error("cannot write the icon");
}

// What the core would do with an intent, as far as the trial does it: it moves the focus, starts and pauses, and
// takes the limit. Nothing is downloaded.
class TrialCore {
public:
    const Snapshot& snapshot() const { return snapshot_; }

    // Whether the intent changed the data.
    bool take(const Intent& intent) {
        using enum DownloadStatus;
        if (const auto* focus = std::get_if<intent::Focus>(&intent)) {
            focused_ = focus->id;
        } else if (const auto* toggle = std::get_if<intent::Toggle>(&intent)) {
            // The row of the reference decides, as in the core.
            const Row* const reference = toggle->reference ? find(*toggle->reference) : nullptr;
            const bool stop = reference != nullptr && reference->in_flight;
            for (const Uuid& id : toggle->targets) {
                Row* const row = find(id);
                if (row == nullptr) continue;
                if (stop) {
                    pause(*row);
                } else if (row->status == Pending || row->status == Paused || row->status == Error) {
                    start(*row);
                }
            }
        } else if (const auto* retry = std::get_if<intent::Retry>(&intent)) {
            for (const Uuid& id : retry->targets) {
                if (Row* const row = find(id); row != nullptr && row->status == Error) start(*row);
            }
        } else if (std::holds_alternative<intent::ResumeAll>(intent)) {
            for (FolderEntry& folder : snapshot_.folders) {
                for (Row& row : folder.rows) {
                    if (row.status == Pending || row.status == Paused) start(row);
                }
            }
        } else if (std::holds_alternative<intent::PauseAll>(intent)) {
            for (FolderEntry& folder : snapshot_.folders) std::ranges::for_each(folder.rows, pause);
        } else if (const auto* started = std::get_if<intent::StartFolder>(&intent)) {
            for (Row& row : rowsOf(started->folder)) {
                if (row.status == Pending) start(row);
            }
        } else if (const auto* stopped = std::get_if<intent::StopFolder>(&intent)) {
            std::ranges::for_each(rowsOf(stopped->folder), pause);
        } else if (const auto* limit = std::get_if<intent::SetMaxConcurrent>(&intent)) {
            snapshot_.limit = limit->limit;
        } else {
            return false;
        }
        settle();
        return true;
    }

private:
    static void start(Row& row) {
        if (row.in_flight) return;
        row.status = DownloadStatus::Downloading;
        row.in_flight = true;
    }

    static void pause(Row& row) {
        if (!row.in_flight) return;
        row.status = DownloadStatus::Paused;
        row.in_flight = false;
        row.waiting = false;
        row.speed.reset();
        row.remaining.reset();
    }

    std::span<Row> rowsOf(const std::string& id) {
        const auto folder = std::ranges::find(snapshot_.folders, id, &FolderEntry::id);
        if (folder == snapshot_.folders.end()) return {};
        return folder->rows;
    }

    Row* find(const Uuid& id) {
        for (FolderEntry& folder : snapshot_.folders) {
            if (const auto row = std::ranges::find(folder.rows, id, &Row::id); row != folder.rows.end()) return &*row;
        }
        const auto row = std::ranges::find(snapshot_.history, id, &Row::id);
        return row == snapshot_.history.end() ? nullptr : &*row;
    }

    // As many runs as the limit allows have a slot, the others wait, and the focused row is described anew.
    void settle() {
        uint32_t running = 0;
        for (FolderEntry& folder : snapshot_.folders) {
            for (Row& row : folder.rows) {
                if (!row.in_flight) continue;
                row.waiting = running >= snapshot_.limit;
                if (row.waiting) {
                    row.speed.reset();
                    row.remaining.reset();
                } else {
                    ++running;
                }
            }
        }
        snapshot_.active = running > 0;
        snapshot_.focused.reset();
        if (const Row* const row = focused_ ? find(*focused_) : nullptr) snapshot_.focused = mockFocus(*row);
    }

    Snapshot snapshot_ = mockSnapshot();
    std::optional<Uuid> focused_;
};

void printIntent(const Intent& intent) {
    std::string detail;
    if (const auto* selected = std::get_if<intent::SelectFolder>(&intent)) {
        detail = " " + selected->folder;
    } else if (const auto* reorder = std::get_if<intent::Reorder>(&intent)) {
        detail = std::format(" of {} downloads", reorder->targets.size());
    } else if (const auto* added = std::get_if<intent::Register>(&intent)) {
        const auto* const pasted = std::get_if<PastedData>(&added->input);
        detail = std::format(" of {} bytes into {}", pasted != nullptr ? pasted->text.size() : 0, added->folder);
    }
    std::println("{}{}", intentName(intent), detail);
    // Shown at once, also when the output goes into a file.
    std::fflush(stdout);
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

void runMain(Renderer renderer) {
    TrialCore core;
    std::optional<Window> window;
    const auto changed = [&core] {
        return ui_event::SnapshotChanged{.snapshot = std::make_shared<const Snapshot>(core.snapshot())};
    };
    WindowServices services;
    // Posted, not given at once: the screen is in the middle of what made it send.
    services.send = [&](const Intent& intent) {
        if (core.take(intent)) {
            window->post(changed());
        } else {
            printIntent(intent);
        }
    };
    services.read_urls = readClipboardUrls;
    services.system_dark = systemUsesDark;
    const tokens::Sizes& sizes = tokens::kComfortable;
    window.emplace(L"dwso UI trial",
                   SIZE{.cx = static_cast<LONG>(sizes.page_width), .cy = static_cast<LONG>(sizes.page_height)},
                   renderer, std::move(services), Caption::Own);
    // The trial serves no pipe.
    MainWindow screen(*window, systemUsesDark(), {.version = "trial"});
    window->attach(screen);
    window->setOnEvent([&screen](const UiEvent& event) { screen.onEvent(event); });
    screen.onEvent(changed());
    window->place(std::nullopt);
    window->drawNow();
    ::ShowWindow(window->hwnd(), SW_SHOWDEFAULT);
    runUntilClosed(*window);
}

}  // namespace
}  // namespace dwso

int wmain(int argc, wchar_t* argv[]) {
    const std::optional<dwso::Options> options =
            dwso::parseOptions(std::span(argv, static_cast<size_t>(argc)).subspan(1));
    if (!options) {
        std::println(stderr,
                     "usage: dwso_ui_trial [--field] [--gpu]\n"
                     "       dwso_ui_trial --png <file> [--dpi <96 to 480>] [--gpu]\n"
                     "       dwso_ui_trial --shots <directory> [--dpi <96 to 480>]\n"
                     "       dwso_ui_trial --icon <file>");
        return 2;
    }
    try {
        // Declared first, so that it outlives every COM object. WIC needs it.
        const auto com = wil::CoInitializeEx(COINIT_APARTMENTTHREADED);
        if (!options->icon.empty()) {
            dwso::writeIcon(options->icon);
        } else if (!options->shots.empty()) {
            dwso::writeShots(*options);
        } else if (!options->png.empty()) {
            dwso::writeSheet(*options);
        } else if (options->field) {
            dwso::runFields(options->renderer);
        } else {
            dwso::runMain(options->renderer);
        }
    } catch (const std::exception& error) {
        std::println(stderr, "{}", error.what());
        return 1;
    }
    return 0;
}
