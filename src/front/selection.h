#ifndef DWSO_FRONT_SELECTION_H_
#define DWSO_FRONT_SELECTION_H_

#include <cstddef>
#include <optional>
#include <set>
#include <span>
#include <vector>

#include "base/uuid.h"

namespace dwso {

// Where a key moves the focus to.
struct Step {
    enum class Kind { Rows, First, Last } kind = Kind::Rows;
    ptrdiff_t rows = 0;  // of Kind::Rows: down, or up when negative
};

// Which rows of the shown list are selected, and which one has the focus. Every operation gets the ids of the list in
// its order, and an id that is not among them does nothing.
//
// The focus is the row that the details and the log follow, and the one that a start or pause is sent for; it can be a
// row that is not selected. The anchor is where a range that is extended with Shift begins.
class Selection {
public:
    bool contains(const Uuid& id) const { return selected_.contains(id); }
    size_t size() const { return selected_.size(); }
    std::optional<Uuid> focus() const { return focus_; }
    // The selected ids in the order of the list, which is the order that a command acts in.
    std::vector<Uuid> targets(std::span<const Uuid> rows) const;
    // The focus, if it changed since the last call; an empty inner value is a focus that went away.
    std::optional<std::optional<Uuid>> takeFocusChange();

    // This row alone.
    void click(std::span<const Uuid> rows, const Uuid& id);
    // With Ctrl: this row is added to the selection or taken from it.
    void toggle(std::span<const Uuid> rows, const Uuid& id);
    // With Shift: the rows from the anchor to this one, and no others.
    void extendTo(std::span<const Uuid> rows, const Uuid& id);
    // A row that is selected keeps the selection, so that a menu can act on all of it.
    void rightClick(std::span<const Uuid> rows, const Uuid& id);
    void selectAll(std::span<const Uuid> rows);
    // Leaves the focus where it is.
    void clear() { selected_.clear(); }
    // Moves the focus. The row is selected alone, or with `extend` the range from the anchor to it.
    void step(std::span<const Uuid> rows, Step to, bool extend);
    // Moves the focus and leaves the selected rows as they are.
    void moveFocus(std::span<const Uuid> rows, Step to);
    void focusRow(std::span<const Uuid> rows, const Uuid& id);
    // What a command acts on where the cursor and the marks are apart: this selection when the focus is in it, else
    // the focused row alone. Without a focus it is empty.
    Selection orFocus() const;
    // Takes in a new list: rows that are gone leave the selection, and a focus whose row is gone moves to the row that
    // took its place, or to the last one.
    void reconcile(std::span<const Uuid> rows);
    // For another list, which starts without a selection and a focus.
    void reset();

private:
    void focusOn(std::span<const Uuid> rows, size_t index);
    // The index that a step leads to, in a list that is not empty.
    size_t targetOf(std::span<const Uuid> rows, Step to) const;

    std::set<Uuid> selected_;
    std::optional<Uuid> focus_;
    size_t focus_index_ = 0;  // where the focus was, so that it can stay at that place when its row goes
    std::optional<Uuid> anchor_;
    std::optional<Uuid> reported_;  // the focus that takeFocusChange last gave
};

}  // namespace dwso

#endif  // DWSO_FRONT_SELECTION_H_
