#ifndef DWSO_TOOLS_GENERATE_LOOK_SVG_H_
#define DWSO_TOOLS_GENERATE_LOOK_SVG_H_

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "source_error.h"
#include "ui/geometry.h"
#include "ui/look_types.h"

// The icons of the sprite of gallery.html and the header of them.

namespace dwso::look {

// One element of a symbol, as absolute moves, lines, cubic curves and closes. The members are those of IconPath.
struct IconShape {
    std::vector<PathStep> steps;
    std::vector<Point> points;
    float line = 0;
};

struct SpriteIcon {
    std::string name;  // of the enumerator: `CloseWindow` for the symbol `i-close-window`
    std::vector<IconShape> shapes;
};

// Every `<symbol>` of the page, in its order. A symbol holds `path`, `rect` and `circle` elements. Any other element,
// attribute or path command is an error. `file` names the page.
std::expected<std::vector<SpriteIcon>, SourceError> parseSprite(std::string_view html, std::string_view file);

std::string iconsHeader(std::span<const SpriteIcon> icons);

}  // namespace dwso::look

#endif  // DWSO_TOOLS_GENERATE_LOOK_SVG_H_
