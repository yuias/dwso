#include "ui/view/toolbar.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>

#include "contract/intent.h"
#include "ui/look_icons.h"
#include "ui/parts.h"

namespace dwso {
namespace {

// What the toolbar holds from the left; no command is a separator.
constexpr std::array<std::optional<Command>, 13> kLeft = {
        Command::AddDialog, Command::Paste,    Command::NewFolder, std::nullopt,    Command::ResumeAll,
        Command::PauseAll,  std::nullopt,      Command::Toggle,    Command::Delete, std::nullopt,
        Command::MoveUp,    Command::MoveDown, std::nullopt};

ElementId buttonId(Command command) { return {.kind = "tool", .key = std::string(commandTextId(command))}; }

// Pause while the focused row has a run, which also counts between two attempts, where it shows as paused. It is the
// rule by which a toggle is decided.
IconName toggleIcon(const Snapshot& snapshot, const ViewState& state) {
    if (!state.history) {
        for (const Row* row : shownRows(snapshot, state)) {
            if (row->id == state.selection.focus()) return row->in_flight ? IconName::Pause : IconName::Start;
        }
    }
    return IconName::Start;
}

IconName iconFor(Command command, const Snapshot& snapshot, const ViewState& state) {
    switch (command) {
        case Command::AddDialog: return IconName::Add;
        case Command::Paste: return IconName::Paste;
        case Command::NewFolder: return IconName::NewFolder;
        case Command::ResumeAll: return IconName::ResumeAll;
        case Command::PauseAll: return IconName::PauseAll;
        case Command::Delete: return IconName::Delete;
        case Command::MoveUp: return IconName::Up;
        case Command::MoveDown: return IconName::Down;
        case Command::OpenSettings: return IconName::Settings;
        default: return toggleIcon(snapshot, state);
    }
}

uint32_t shownLimit(const ViewState& state, const Snapshot& snapshot) {
    return state.sent_limit ? state.sent_limit->value : snapshot.limit;
}

}  // namespace

void drawToolbar(Frame& frame, const Rect& area, ViewState& state) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    frame.canvas.fillRect(area, p.chrome);
    frame.canvas.fillRect({.x = area.x, .y = area.y, .width = area.width, .height = sizes.hairline}, p.line);

    const float side = sizes.icon_btn_size;
    const auto button = [&](Command command, float left) {
        parts::iconButton(frame, buttonId(command),
                          {.x = left, .y = area.y + (area.height - side) / 2, .width = side, .height = side},
                          iconFor(command, frame.snapshot, state), t.text(commandTextId(command)),
                          canRun(command, state, frame.snapshot));
    };

    float x = area.x + sizes.bar_padding;
    for (const std::optional<Command>& command : kLeft) {
        if (command) {
            button(*command, x);
            x += side + sizes.bar_gap;
        } else {
            x += sizes.tool_sep_margin;
            frame.canvas.fillRect({.x = x,
                                   .y = area.y + (area.height - sizes.icon_size) / 2,
                                   .width = sizes.hairline,
                                   .height = sizes.icon_size},
                                  p.border);
            x += sizes.hairline + sizes.tool_sep_margin + sizes.bar_gap;
        }
    }

    // The label of the limit, then its box.
    const float end = area.x + area.width - sizes.bar_padding;
    x += sizes.space_2;
    x += parts::text(frame, t.text("gui-limit"), frame.look.body, p.muted,
                     {.x = x, .y = area.y, .width = end - x, .height = area.height})
                 .width +
         sizes.tool_label_margin + sizes.bar_gap;
    const std::string tip = t.text("gui-limit-tip");
    parts::field(frame, {.kind = "limit"},
                 {.x = x,
                  .y = area.y + (area.height - sizes.control_height) / 2,
                  .width = sizes.number_box_width,
                  .height = sizes.control_height},
                 state.limit_box, tip, tip);

    button(Command::OpenSettings, end - side);
}

std::optional<Command> toolbarCommand(const ElementId& id) {
    if (id == buttonId(Command::OpenSettings)) return Command::OpenSettings;
    for (const std::optional<Command>& command : kLeft) {
        if (command && id == buttonId(*command)) return command;
    }
    return std::nullopt;
}

void restoreLimit(ViewState& state, const Snapshot& snapshot) {
    state.limit_box.setText(std::to_string(shownLimit(state, snapshot)));
}

void commitLimit(ViewState& state, const Snapshot& snapshot, WindowHost& host) {
    std::string_view typed = state.limit_box.text();
    typed.remove_prefix(std::min(typed.find_first_not_of(' '), typed.size()));
    typed = typed.substr(0, typed.find_last_not_of(' ') + 1);
    uint32_t value = 0;
    const char* const last = typed.data() + typed.size();
    const auto [stopped, error] = std::from_chars(typed.data(), last, value);
    if (error == std::errc{} && stopped == last && value >= 1 && value != shownLimit(state, snapshot)) {
        state.notice.reset();
        state.sent_limit = SentLimit{.value = value, .from = snapshot.limit};
        host.send(intent::SetMaxConcurrent{.limit = value});
    }
    restoreLimit(state, snapshot);
}

}  // namespace dwso
