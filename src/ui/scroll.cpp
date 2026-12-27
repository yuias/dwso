#include "ui/scroll.h"

#include <algorithm>
#include <ranges>

namespace dwso {
namespace {

// One axis of an area, so that both are handled by the same code.
struct Along {
    float ScrollState::* offset;
    float Rect::* start;
    float Rect::* length;
    float ScrollArea::* content;
};

Along alongOf(ScrollAxis axis) {
    if (axis == ScrollAxis::X) {
        return {.offset = &ScrollState::x,
                .start = &Rect::x,
                .length = &Rect::width,
                .content = &ScrollArea::content_width};
    }
    return {.offset = &ScrollState::y,
            .start = &Rect::y,
            .length = &Rect::height,
            .content = &ScrollArea::content_height};
}

float limitOf(const ScrollArea& area, const Along& along) {
    return std::max(0.0F, area.*along.content - area.view.*along.length);
}

void moveTo(const ScrollArea& area, const Along& along, float offset) {
    area.state->*along.offset = std::clamp(offset, 0.0F, limitOf(area, along));
}

}  // namespace

void clampScroll(const ScrollArea& area) {
    for (const ScrollAxis axis : {ScrollAxis::X, ScrollAxis::Y}) {
        const Along along = alongOf(axis);
        moveTo(area, along, area.state->*along.offset);
    }
}

bool scrollByWheel(std::span<const ScrollArea> areas, Point at, float x, float y, float rows) {
    for (const ScrollArea& area : std::views::reverse(areas)) {
        if (!contains(area.view, at)) continue;
        const ScrollState before = *area.state;
        const float step = rows * area.row;
        moveTo(area, alongOf(ScrollAxis::X), before.x + x * std::min(step, area.view.width));
        moveTo(area, alongOf(ScrollAxis::Y), before.y - y * std::min(step, area.view.height));
        return area.state->x != before.x || area.state->y != before.y;
    }
    return false;
}

std::optional<ScrollBar> scrollBar(const ScrollArea& area, ScrollAxis axis, float width) {
    const Along along = alongOf(axis);
    const float limit = limitOf(area, along);
    if (limit <= 0) return std::nullopt;

    Rect track = area.view;
    if (axis == ScrollAxis::X) {
        track.y += track.height - width;
        track.height = width;
    } else {
        track.x += track.width - width;
        track.width = width;
    }
    // Where both bars are shown, neither takes the corner.
    if (limitOf(area, alongOf(axis == ScrollAxis::X ? ScrollAxis::Y : ScrollAxis::X)) > 0) {
        track.*along.length = std::max(0.0F, track.*along.length - width);
    }

    const float room = track.*along.length;
    const float share = area.view.*along.length / area.*along.content;
    const float length = std::min(room, std::max(kShortestThumb, room * share));
    Rect thumb = track;
    thumb.*along.length = length;
    thumb.*along.start += (room - length) * std::clamp(area.state->*along.offset / limit, 0.0F, 1.0F);
    return ScrollBar{.track = track, .thumb = thumb};
}

void pageScroll(const ScrollArea& area, ScrollAxis axis, Point at, float width) {
    const std::optional<ScrollBar> bar = scrollBar(area, axis, width);
    if (!bar) return;
    const Along along = alongOf(axis);
    const float point = axis == ScrollAxis::X ? at.x : at.y;
    const float thumb = bar->thumb.*along.start;
    float page = 0;
    if (point < thumb) page = -(area.view.*along.length);
    if (point >= thumb + bar->thumb.*along.length) page = area.view.*along.length;
    moveTo(area, along, area.state->*along.offset + page);
}

void dragThumb(const ScrollArea& area, ScrollAxis axis, float thumb_start, float width) {
    const std::optional<ScrollBar> bar = scrollBar(area, axis, width);
    if (!bar) return;
    const Along along = alongOf(axis);
    const float room = bar->track.*along.length - bar->thumb.*along.length;
    if (room <= 0) return;
    moveTo(area, along, (thumb_start - bar->track.*along.start) / room * limitOf(area, along));
}

ElementId scrollBarId(const ScrollArea& area, ScrollAxis axis) {
    return {.kind = axis == ScrollAxis::X ? "scroll-x" : "scroll-y",
            .key = std::string(area.id.kind) + '/' + area.id.key};
}

std::optional<ScrollBarOf> scrollOfBar(std::span<const ScrollArea> areas, const ElementId& bar) {
    for (const ScrollArea& area : areas) {
        for (const ScrollAxis axis : {ScrollAxis::X, ScrollAxis::Y}) {
            if (scrollBarId(area, axis) == bar) return ScrollBarOf{.area = &area, .axis = axis};
        }
    }
    return std::nullopt;
}

}  // namespace dwso
