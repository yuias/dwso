#include "ui/view/log.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "model/task.h"
#include "ui/parts.h"

namespace dwso {
namespace {

// The time, the level in a box of five characters, the message. text_end is where the message is cut.
void drawLine(Frame& frame, const LogEntry& entry, size_t index, const Rect& line, float text_end) {
    const tokens::Palette& p = frame.look.palette;
    const tokens::Sizes& sizes = frame.look.sizes;
    const TextStyle& style = frame.look.log;
    const auto [level, color] = [&]() -> std::pair<const char*, Color> {
        switch (entry.level) {
            case LogLevel::Info: return {"INFO", p.log_info};
            case LogLevel::Warn: return {"WARN", p.log_warn};
            case LogLevel::Error: return {"ERROR", p.log_error};
        }
        return {"INFO", p.log_info};
    }();

    float x = line.x + sizes.pane_padding;
    // The time of day of `YYYY-MM-DD hh:mm:ss`.
    const Rect time = parts::text(frame, localTimeText(entry.timestamp).substr(11, 8), style, p.muted,
                                  {.x = x, .y = line.y, .width = text_end - x, .height = line.height});
    x += time.width + sizes.space_4;
    parts::text(frame, level, style, color, {.x = x, .y = line.y, .width = text_end - x, .height = line.height});
    x += 5 * frame.text.get("0", style).width() + sizes.space_4;

    // A message of several lines is one line here.
    std::string message = entry.message;
    std::ranges::replace(message, '\r', ' ');
    std::ranges::replace(message, '\n', ' ');
    parts::tippedText(frame, {.kind = "logline", .key = std::to_string(index)}, message, style, color,
                      {.x = x, .y = line.y, .width = std::max(0.0F, text_end - x), .height = line.height});
}

void drawLines(Frame& frame, const Rect& body, const DownloadTask& task, LogPlace& place) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const std::vector<LogEntry>& lines = task.logs;
    const float row = sizes.log_row_height;
    // A whole number of rows, so that no line is cut at either end. A log that fills it hangs from the bottom of the
    // pane; a shorter one starts under the title.
    const float room = std::max(0.0F, body.height - 2 * sizes.log_padding);
    const float height = room >= row ? std::floor(room / row) * row : room;
    const float content = static_cast<float>(lines.size()) * row;
    const float top = content > height ? body.y + body.height - sizes.log_padding - height : body.y + sizes.log_padding;
    const Rect view{.x = body.x, .y = top, .width = body.width, .height = height};
    const float end = std::max(0.0F, content - height);

    // The user moved the log since the last frame: it goes on following its end only if that is where it was left.
    if (place.scroll.y != place.drawn_y) place.follows = place.scroll.y >= place.drawn_end - 0.5F;
    if (place.follows) {
        place.scroll.y = end;
    } else {
        // The view hangs from the bottom, so the line there stays when the height changes.
        place.scroll.y = std::round((place.scroll.y - (height - place.drawn_height)) / row) * row;
    }
    const ScrollArea scrolling{.id = {.kind = "log", .key = task.id.text()},
                               .view = view,
                               .content_width = view.width,
                               .content_height = content,
                               .state = &place.scroll,
                               .row = row};
    frame.addScroll(scrolling);
    if (place.scroll.y >= end - 0.5F) place.follows = true;
    place.drawn_y = place.scroll.y;
    place.drawn_end = end;
    place.drawn_height = height;

    // The padding is measured from the edge of the pane. A bar lies in it, or covers more where it is wider.
    const float padding = content > height ? std::max(sizes.pane_padding, sizes.scrollbar_width) : sizes.pane_padding;
    const float text_end = view.x + view.width - padding;
    frame.pushClip(view);
    const auto first = std::min(lines.size(), static_cast<size_t>(place.scroll.y / row));
    const auto last = std::min(lines.size(), static_cast<size_t>(std::ceil((place.scroll.y + height) / row)));
    for (size_t i = first; i < last; ++i) {
        drawLine(frame, lines[i], i,
                 {.x = view.x,
                  .y = view.y + static_cast<float>(i) * row - place.scroll.y,
                  .width = view.width,
                  .height = row},
                 text_end);
    }
    frame.popClip();
    parts::scrollBars(frame, scrolling);
}

}  // namespace

void drawLog(Frame& frame, const Rect& area, ViewState& state) {
    const tokens::Sizes& sizes = frame.look.sizes;
    const Translator& t = *frame.snapshot.translator;
    frame.canvas.fillRect(area, frame.look.palette.field);
    parts::closablePaneTitle(frame, {.x = area.x, .y = area.y, .width = area.width, .height = sizes.header_height},
                             t.text("gui-log"), {.kind = "close", .key = "log"}, t.text("gui-hide-log"));
    if (const FocusedTask* shown = shownTask(frame.snapshot, state)) {
        drawLines(frame,
                  {.x = area.x,
                   .y = area.y + sizes.header_height,
                   .width = area.width,
                   .height = std::max(0.0F, area.height - sizes.header_height)},
                  shown->task, state.log_places[shown->task.id]);
    }
}

void onLog(const ElementId& id, ViewState& state) {
    if (id == ElementId{.kind = "close", .key = "log"}) state.panes.log = false;
}

}  // namespace dwso
