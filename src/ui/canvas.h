#ifndef DWSO_UI_CANVAS_H_
#define DWSO_UI_CANVAS_H_

#include "ui/geometry.h"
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
    // The layout must come from the TextSystem of the same shell as this canvas.
    virtual void drawText(const TextLayout& layout, Point top_left, const Color& color) = 0;
};

}  // namespace dwso

#endif  // DWSO_UI_CANVAS_H_
