#include "ui/dialogs/info.h"

#include <array>
#include <optional>
#include <string_view>
#include <vector>

#include "contract/translator.h"
#include "front/command.h"
#include "ui/keys.h"
#include "ui/parts.h"

namespace dwso {
namespace {

// `.key-row`, the column of the key.
constexpr float kKeyColumnWidth = 15 * kChWidth;

// A line of the list: a command with its key, else a key that is no command.
struct Line {
    std::optional<Command> command{};
    std::string_view key{};   // the key as written
    std::string_view text{};  // the id of what it does
};

// The first half is the left column.
constexpr std::array<Line, 18> kLines = {{
        {.command = Command::AddDialog},
        {.command = Command::Paste},
        {.command = Command::Toggle},
        {.command = Command::Delete},
        {.command = Command::Undo},
        {.command = Command::Edit},
        {.command = Command::CopyUrl},
        {.command = Command::MoveUp},
        {.command = Command::MoveDown},
        {.command = Command::SelectAll},
        // Escape is Clear selection, and closes a dialog first.
        {.command = Command::ClearSelection, .text = "gui-key-escape"},
        {.key = "Tab", .text = "gui-key-tab"},
        {.command = Command::OpenSettings},
        {.command = Command::Shortcuts},
        {.command = Command::Quit},
        {.text = "gui-key-arrows"},
        {.key = "Home, End", .text = "gui-key-home-end"},
        {.key = "Page Up, Down", .text = "gui-key-page"},
}};
constexpr size_t kRows = (kLines.size() + 1) / 2;

std::vector<DialogButton> closeButton(const Translator& t) { return {{.label = t.text("gui-close"), .primary = true}}; }

}  // namespace

DialogView ShortcutsDialog::view(Frame& frame, float /*width*/) {
    const Translator& t = *frame.snapshot.translator;
    const tokens::Sizes& sizes = frame.look.sizes;
    const float height = static_cast<float>(kRows) * sizes.row_height + static_cast<float>(kRows - 1) * sizes.space_1;
    Block list{
            .height = height, .draw = [](Frame& in, const Rect& rect) {
                const Translator& texts = *in.snapshot.translator;
                const tokens::Sizes& s = in.look.sizes;
                const float column = (rect.width - s.space_6) / 2;
                for (size_t i = 0; i < kLines.size(); ++i) {
                    const Line& line = kLines[i];
                    std::string key = line.command ? shortcutLabel(*line.command) : std::string(line.key);
                    if (key.empty()) key = texts.text("gui-key-arrows-name");
                    const std::string what = texts.text(line.text.empty() ? commandTextId(*line.command) : line.text);
                    const size_t at = i % kRows;
                    const Rect row{.x = rect.x + (i < kRows ? 0 : column + s.space_6),
                                   .y = rect.y + static_cast<float>(at) * (s.row_height + s.space_1),
                                   .width = column,
                                   .height = s.row_height};
                    const std::string index = std::to_string(i);
                    parts::tippedText(in, {.kind = "key", .key = index}, key, in.look.small_text, in.look.palette.muted,
                                      {.x = row.x, .y = row.y, .width = kKeyColumnWidth, .height = row.height});
                    parts::tippedText(in, {.kind = "key-text", .key = index}, what, in.look.body, in.look.palette.text,
                                      {.x = row.x + kKeyColumnWidth,
                                       .y = row.y,
                                       .width = row.width - kKeyColumnWidth,
                                       .height = row.height});
                }
            }};
    return {.title = t.text(commandTextId(Command::Shortcuts)),
            .body = {std::move(list)},
            .buttons = closeButton(t),
            .wide = true};
}

DialogView AboutDialog::view(Frame& frame, float /*width*/) {
    const Translator& t = *frame.snapshot.translator;
    return {.title = t.text(commandTextId(Command::About)),
            .body = {fact(frame, "version", t.text("gui-about-version"), program_.version),
                     fact(frame, "pipe", t.text("gui-about-pipe"), program_.pipe)},
            .buttons = closeButton(t)};
}

}  // namespace dwso
