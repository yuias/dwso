#ifndef DWSO_UI_EVENT_H_
#define DWSO_UI_EVENT_H_

#include <cstddef>
#include <string>
#include <vector>

#include "ui/geometry.h"

namespace dwso {

// The keys up to Z are those of a text field; the ones after it belong to the window around it.
enum class Key {
    Other,
    Left,
    Right,
    Home,
    End,
    Backspace,
    Delete,
    A,
    C,
    V,
    X,
    Y,
    Z,
    Up,
    Down,
    PageUp,
    PageDown,
    Tab,
    Enter,
    Escape,
    Space,
    F1,
    F2,
    F10,
    Menu,
    N,
    Q,
    Comma
};

enum class Button { Left, Right };

struct KeyEvent {
    Key key;
    bool shift;
    bool ctrl;
    bool alt;
    bool repeat = false;  // of a key that is held down
};

// A press of a button of the pointer, or a move while the left one is down.
struct PointerEvent {
    Point position;
    bool shift;
    int click_count;
    bool ctrl = false;
};

// In notches: y > 0 is up and x > 0 is right. Shift is already turned into x.
struct WheelEvent {
    Point position;
    float x;
    float y;
    bool ctrl;
    float rows = 3;  // what a notch moves, as Windows has set it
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
