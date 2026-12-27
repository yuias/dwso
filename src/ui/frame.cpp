#include "ui/frame.h"

#include <algorithm>
#include <ranges>
#include <utility>

namespace dwso {

const Element* elementAt(std::span<const Element> elements, Point at) {
    for (const Element& element : std::views::reverse(elements)) {
        if (element.role != Role::Text && contains(element.rect, at)) return &element;
    }
    return nullptr;
}

const Element* findElement(std::span<const Element> elements, const ElementId& id) {
    const auto found = std::ranges::find(elements, id, &Element::id);
    return found == elements.end() ? nullptr : &*found;
}

const Element* tooltipAt(std::span<const Element> elements, Point at) {
    for (const Element& element : std::views::reverse(elements)) {
        if (!contains(element.rect, at)) continue;
        if (!element.tooltip.empty()) return &element;
        // What lies below an element that the pointer is on is hidden from it.
        if (element.role != Role::Text) return nullptr;
    }
    return nullptr;
}

void Pointer::move(std::span<const Element> elements, Point at) {
    const Element* const element = elementAt(elements, at);
    hovered.reset();
    if (element != nullptr && (!down || pressed == element->id)) hovered = element->id;
}

void Pointer::press(std::span<const Element> elements, Point at) {
    pressed.reset();
    down = false;
    move(elements, at);
    pressed = hovered;
    down = true;
}

std::optional<ElementId> Pointer::release(std::span<const Element> elements, Point at) {
    const Element* const element = elementAt(elements, at);
    std::optional<ElementId> clicked;
    if (element != nullptr && element->enabled && pressed == element->id) clicked = element->id;
    pressed.reset();
    down = false;
    move(elements, at);
    return clicked;
}

void Pointer::cancel() {
    hovered.reset();
    pressed.reset();
    down = false;
}

void Frame::add(Element element) {
    if (!clips_.empty()) {
        if (element.tab_stop) {
            element.whole = element.rect;
            // The clip of a scroll area lies inside its view. The innermost one was registered last. Edges that are the
            // same can differ in the last bit after intersect().
            const Rect& clip = clips_.back();
            for (const ScrollArea& area : std::views::reverse(scrolls_)) {
                const Rect both = intersect(area.view, clip);
                if (clip.width - both.width < 0.5F && clip.height - both.height < 0.5F) {
                    element.scroll_area = area.id;
                    break;
                }
            }
        }
        element.rect = intersect(element.rect, clips_.back());
        // A tab stop that is not seen at all stays, without a place that the pointer finds.
        if ((element.rect.width <= 0 || element.rect.height <= 0) && !element.scroll_area) return;
    }
    elements_.push_back(std::move(element));
}

void Frame::addScroll(ScrollArea area) {
    clampScroll(area);
    scrolls_.push_back(std::move(area));
}

void Frame::pushClip(const Rect& rect) {
    clips_.push_back(clips_.empty() ? rect : intersect(rect, clips_.back()));
    canvas.pushClip(rect);
}

void Frame::popClip() {
    clips_.pop_back();
    canvas.popClip();
}

}  // namespace dwso
