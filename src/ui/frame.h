#ifndef DWSO_UI_FRAME_H_
#define DWSO_UI_FRAME_H_

#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "contract/snapshot.h"
#include "ui/canvas.h"
#include "ui/event.h"
#include "ui/geometry.h"
#include "ui/look.h"
#include "ui/scroll.h"
#include "ui/text_cache.h"

namespace dwso {

class TextField;

// Text is a cut text whose whole is its tooltip: the pointer and its button go to what lies below it.
enum class Role {
    Button,
    CheckBox,
    ComboBox,
    Dialog,
    ListItem,
    MenuItem,
    Pane,
    ScrollBar,
    Splitter,
    Tab,
    Text,
    TextField,
    TreeItem
};

// Something of a frame that the user can use or that has a name.
struct Element {
    ElementId id;
    Rect rect;
    Role role;
    std::string name;  // never empty
    bool enabled = true;
    bool selected = false;
    std::string tooltip{};
    CursorKind cursor = CursorKind::Arrow;
    TextField* field = nullptr;
    // A stop of Tab in a dialog.
    bool tab_stop = false;
    // Of a tab stop in a scroll area, filled in by Frame: where it is before it is cut, and the area, so that the focus
    // can bring it into view.
    Rect whole{};
    std::optional<ElementId> scroll_area{};
};

// The upmost element at a point that the pointer can use; null where there is none. All three functions take elements
// from below to above, as a frame registers them.
const Element* elementAt(std::span<const Element> elements, Point at);
const Element* findElement(std::span<const Element> elements, const ElementId& id);
// The element whose tooltip a pointer that rests here is shown.
const Element* tooltipAt(std::span<const Element> elements, Point at);

// What the pointer and its left button are on. The functions take the elements of the last frame.
struct Pointer {
    std::optional<ElementId> hovered{};
    std::optional<ElementId> pressed{};
    bool down = false;  // the button, also when it was pressed where there is no element

    // While the button is down, nothing but the pressed element is hovered.
    void move(std::span<const Element> elements, Point at);
    void press(std::span<const Element> elements, Point at);
    // Gives the element that was clicked: the one that was pressed, when the button is released on it.
    std::optional<ElementId> release(std::span<const Element> elements, Point at);
    void leave() { hovered.reset(); }  // the pointer left the window
    void cancel();                     // the capture was lost
};

// One drawing pass.
class Frame {
public:
    Frame(Canvas& canvas_to_draw, TextCache& texts, const Look& used_look, const Snapshot& shown,
          const Pointer& pointer_state)
        : canvas(canvas_to_draw), text(texts), look(used_look), snapshot(shown), pointer(pointer_state) {}

    Canvas& canvas;
    TextCache& text;
    const Look& look;
    const Snapshot& snapshot;
    const Pointer& pointer;

    // A later element lies above an earlier one.
    void add(Element element);
    // Also brings the state into what the content allows.
    void addScroll(ScrollArea area);
    // Cuts what is drawn, and the elements that are added, until popClip.
    void pushClip(const Rect& rect);
    void popClip();

    // What is drawn while this is set lies below a menu or a dialog, so it does not show the pointer.
    bool covered = false;
    bool hovered(const ElementId& id) const { return !covered && pointer.hovered == id; }
    bool pressed(const ElementId& id) const { return !covered && pointer.pressed == id; }
    // The control that shows the ring of the focus.
    std::optional<ElementId> ring{};
    bool ringed(const ElementId& id) const { return ring == id; }

    std::span<const Element> elements() const { return elements_; }
    std::span<const ScrollArea> scrolls() const { return scrolls_; }
    // Hands over what was registered, for the input until the next frame.
    std::vector<Element> takeElements() { return std::move(elements_); }
    std::vector<ScrollArea> takeScrolls() { return std::move(scrolls_); }

private:
    std::vector<Element> elements_;
    std::vector<ScrollArea> scrolls_;
    std::vector<Rect> clips_;  // each one inside those before it
};

}  // namespace dwso

#endif  // DWSO_UI_FRAME_H_
