#ifndef DWSO_SHELL_WINDOWS_ICON_H_
#define DWSO_SHELL_WINDOWS_ICON_H_

#include <windows.h>

#include <wil/resource.h>

#include <cstdint>
#include <vector>

#include "shell/windows/d2d_canvas.h"
#include "ui/geometry.h"
#include "ui/look_icons.h"

namespace dwso {

// A symbol of the design in this colour, `pixels` wide and high, and transparent around the lines: 0xAARRGGBB with
// colours that are not multiplied by their alpha, row by row from the top. The canvas draws it, so it must not be
// between beginDraw and endDraw. Empty when the device is lost; other failures throw.
std::vector<uint32_t> iconPixels(D2DCanvas& canvas, IconName name, const Color& color, int pixels);

// The same picture as an icon of Windows. Empty when it cannot be made.
wil::unique_hicon makeIcon(D2DCanvas& canvas, IconName name, const Color& color, int pixels);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_ICON_H_
