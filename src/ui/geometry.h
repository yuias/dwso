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

struct Color {
    float r = 0;
    float g = 0;
    float b = 0;
    float a = 1;

    bool operator==(const Color&) const = default;
};

}  // namespace dwso

#endif  // DWSO_UI_GEOMETRY_H_
