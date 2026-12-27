#ifndef DWSO_UI_SCROLL_H_
#define DWSO_UI_SCROLL_H_

#include <optional>
#include <span>
#include <string>

#include "ui/geometry.h"

namespace dwso {

// What names a thing that can be used, so that it is found again in a later frame. The kind is a literal.
struct ElementId {
    std::string_view kind;
    std::string key{};

    bool operator==(const ElementId&) const = default;
};

// How far a content is moved up and to the left.
struct ScrollState {
    float x = 0;
    float y = 0;
};

struct ScrollArea {
    ElementId id;
    Rect view;  // what is seen of the content
    float content_width = 0;
    float content_height = 0;
    ScrollState* state = nullptr;  // lives longer than the frame that registers the area
    float row = 0;                 // the height that a notch of the wheel counts in
};

enum class ScrollAxis { X, Y };

inline constexpr float kShortestThumb = 24;
// What a notch of the wheel moves when Windows has set nothing else.
inline constexpr float kRowsPerNotch = 3;

// Brings the state into what the content allows.
void clampScroll(const ScrollArea& area);

// Notches of the wheel: y > 0 is up and x > 0 is right. Moves the upmost area under the point and tells whether it
// moved. A notch never moves further than what is seen, so nothing is skipped. The areas are in the order in which they
// were registered.
bool scrollByWheel(std::span<const ScrollArea> areas, Point at, float x, float y, float rows = kRowsPerNotch);

struct ScrollBar {
    Rect track;
    Rect thumb;
};

// The bar of one axis, which lies over the content at its edge; nothing when the content fits. width is its thickness.
std::optional<ScrollBar> scrollBar(const ScrollArea& area, ScrollAxis axis, float width);
// For a press on the track beside the thumb: moves by what is seen, towards the point.
void pageScroll(const ScrollArea& area, ScrollAxis axis, Point at, float width);
// For a drag of the thumb: moves the content so that the thumb starts there, as far as the track allows.
void dragThumb(const ScrollArea& area, ScrollAxis axis, float thumb_start, float width);

// The id of the element of a bar, and the area and axis that such an id names.
ElementId scrollBarId(const ScrollArea& area, ScrollAxis axis);
struct ScrollBarOf {
    const ScrollArea* area;
    ScrollAxis axis;
};
std::optional<ScrollBarOf> scrollOfBar(std::span<const ScrollArea> areas, const ElementId& bar);

}  // namespace dwso

#endif  // DWSO_UI_SCROLL_H_
