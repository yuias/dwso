#ifndef DWSO_UI_CANVAS_H_
#define DWSO_UI_CANVAS_H_

#include <optional>

#include "ui/geometry.h"
#include "ui/look_types.h"
#include "ui/text_layout.h"

namespace dwso {

class Canvas {
public:
    virtual ~Canvas() = default;
    virtual void fillRect(const Rect& rect, const Color& color, float radius = 0) = 0;
    // The line lies inside the rectangle.
    virtual void strokeRect(const Rect& rect, const Color& color, float width, float radius = 0) = 0;
    virtual void pushClip(const Rect& rect) = 0;
    virtual void popClip() = 0;
    // The square of 16 by 16 of the icon fills the rectangle. Ends and joins of the lines are round.
    virtual void drawIcon(const Icon& icon, const Rect& rect, const Color& color) = 0;
    // A dashed outline inside the rectangle: a dash is two widths long and a gap one.
    virtual void dashRect(const Rect& rect, const Color& color, float width) = 0;
    // The shadow of a rounded rectangle, to be drawn before what casts it. It fades out over the blur of the shadow on
    // each side of the edge.
    virtual void dropShadow(const Rect& rect, float radius, const Shadow& shadow) = 0;
    // The layout must come from the TextSystem of the same shell as this canvas. With a prefix colour, the strong
    // prefix of its style has that colour.
    virtual void drawText(const TextLayout& layout, Point top_left, const Color& color,
                          std::optional<Color> prefix = {}) = 0;
};

}  // namespace dwso

#endif  // DWSO_UI_CANVAS_H_
