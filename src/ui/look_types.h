#ifndef DWSO_UI_LOOK_TYPES_H_
#define DWSO_UI_LOOK_TYPES_H_

#include <cstdint>
#include <span>

#include "ui/geometry.h"

// What the headers of the look are made of, which are generated during the build from design/mock.

namespace dwso {

struct Shadow {
    float x = 0;
    float y = 0;
    float blur = 0;
    Color color{};
};

// Move and Line take one point each, Cubic three and Close none.
enum class PathStep : uint8_t { Move, Line, Cubic, Close };

// In a square of 16 by 16. Only stroked.
struct IconPath {
    std::span<const PathStep> steps;
    std::span<const Point> points;
    float line;  // the width of the stroke
};

struct Icon {
    std::span<const IconPath> paths;
};

}  // namespace dwso

#endif  // DWSO_UI_LOOK_TYPES_H_
