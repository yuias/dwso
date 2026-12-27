#ifndef DWSO_UI_EVENT_H_
#define DWSO_UI_EVENT_H_

#include <cstddef>
#include <string>
#include <vector>

#include "ui/geometry.h"

namespace dwso {

enum class Key { Other, Left, Right, Home, End, Backspace, Delete, A, C, V, X, Y, Z };

struct KeyEvent {
    Key key;
    bool shift;
    bool ctrl;
    bool alt;
};

// The left button of the pointer.
struct PointerEvent {
    Point position;
    bool shift;
    int click_count;
};

// One run per clause: two converted clauses side by side stay two runs, drawn with a gap of 1 between the lines.
enum class RunKind { Input, Converted, TargetConverted, TargetNotConverted, InputError };

struct CompositionRun {
    size_t begin;  // offsets in Composition::text
    size_t end;
    RunKind kind;
};

struct Composition {
    std::string text;
    std::vector<CompositionRun> runs;
    size_t caret = 0;
};

enum class CompositionEnd { Complete, Cancel };

enum class CursorKind { Arrow, IBeam, ResizeHorizontal, ResizeVertical };

}  // namespace dwso

#endif  // DWSO_UI_EVENT_H_
