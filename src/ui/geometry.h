#ifndef DWSO_UI_GEOMETRY_H_
#define DWSO_UI_GEOMETRY_H_

namespace dwso {

// Lengths are in units of 1/96 inch.
struct Point {
    float x = 0;
    float y = 0;
};

struct Rect {
    float x = 0;
    float y = 0;
    float width = 0;
    float height = 0;

    bool operator==(const Rect&) const = default;
};

struct Size {
    float width = 0;
    float height = 0;
};

// The right and lower edges belong to what follows.
constexpr bool contains(const Rect& rect, Point point) {
    return point.x >= rect.x && point.x < rect.x + rect.width && point.y >= rect.y && point.y < rect.y + rect.height;
}

// What both cover; without a size where they do not overlap.
constexpr Rect intersect(const Rect& first, const Rect& second) {
    const float x = first.x > second.x ? first.x : second.x;
    const float y = first.y > second.y ? first.y : second.y;
    const float right =
            first.x + first.width < second.x + second.width ? first.x + first.width : second.x + second.width;
    const float bottom =
            first.y + first.height < second.y + second.height ? first.y + first.height : second.y + second.height;
    return {.x = x, .y = y, .width = right > x ? right - x : 0, .height = bottom > y ? bottom - y : 0};
}

struct Color {
    float r = 0;
    float g = 0;
    float b = 0;
    float a = 1;

    bool operator==(const Color&) const = default;
};

}  // namespace dwso

#endif  // DWSO_UI_GEOMETRY_H_
