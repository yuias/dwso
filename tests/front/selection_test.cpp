#include "front/selection.h"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <vector>

namespace dwso {
namespace {

Uuid id(int number) {
    Uuid out;
    out.bytes[15] = static_cast<uint8_t>(number);
    return out;
}

const std::vector<Uuid> kRows = {id(1), id(2), id(3), id(4), id(5)};

TEST_CASE("A click selects one row, Ctrl adds and takes away, and Shift selects from the anchor") {
    Selection s;
    s.click(kRows, id(2));
    CHECK(s.targets(kRows) == std::vector{id(2)});
    s.toggle(kRows, id(4));
    CHECK(s.targets(kRows) == std::vector{id(2), id(4)});
    s.toggle(kRows, id(4));
    CHECK(s.targets(kRows) == std::vector{id(2)});
    CHECK(s.focus() == id(4));
    // The anchor is the row of the last click, also of one that took it from the selection.
    s.extendTo(kRows, id(2));
    CHECK(s.targets(kRows) == std::vector{id(2), id(3), id(4)});
    CHECK(s.focus() == id(2));
}

TEST_CASE("The focus moves to the row that takes the place of one that is gone") {
    Selection s;
    s.click(kRows, id(3));
    const std::vector<Uuid> without = {id(1), id(2), id(4), id(5)};
    s.reconcile(without);
    CHECK(s.focus() == id(4));
    CHECK(s.size() == 0);
}

TEST_CASE("The focus moves to the last row when the last one is gone, and nowhere in an empty list") {
    Selection s;
    s.click(kRows, id(5));
    s.reconcile(std::vector{id(1), id(2)});
    CHECK(s.focus() == id(2));
    s.reconcile({});
    CHECK(s.focus() == std::nullopt);
}

TEST_CASE("An id that the list does not have does nothing") {
    Selection s;
    s.click(kRows, id(1));
    s.click(kRows, id(9));
    s.toggle(kRows, id(9));
    s.extendTo(kRows, id(9));
    s.rightClick(kRows, id(9));
    CHECK(s.targets(kRows) == std::vector{id(1)});
    CHECK(s.focus() == id(1));
}

TEST_CASE("A right click keeps a selection that it is in, and replaces one that it is not in") {
    Selection s;
    s.click(kRows, id(1));
    s.toggle(kRows, id(2));
    s.rightClick(kRows, id(1));
    CHECK(s.targets(kRows) == std::vector{id(1), id(2)});
    CHECK(s.focus() == id(1));
    s.rightClick(kRows, id(5));
    CHECK(s.targets(kRows) == std::vector{id(5)});
}

TEST_CASE("A step with Shift selects from the anchor and stops at the end of the list") {
    Selection s;
    s.click(kRows, id(3));
    s.step(kRows, {.rows = 10}, true);
    CHECK(s.targets(kRows) == std::vector{id(3), id(4), id(5)});
    s.step(kRows, {.kind = Step::Kind::First}, false);
    CHECK(s.targets(kRows) == std::vector{id(1)});
}

TEST_CASE("A change of the focus is given once") {
    // Spelled out, because std::optional(x) of an optional gives a copy and not one around it.
    using Change = std::optional<std::optional<Uuid>>;
    Selection s;
    CHECK_FALSE(s.takeFocusChange().has_value());
    s.click(kRows, id(2));
    CHECK(s.takeFocusChange() == Change(std::optional<Uuid>(id(2))));
    CHECK_FALSE(s.takeFocusChange().has_value());
    s.reset();
    CHECK(s.takeFocusChange() == Change(std::in_place));
}

TEST_CASE("Moving the focus keeps the marks") {
    Selection s;
    s.toggle(kRows, id(2));
    s.toggle(kRows, id(3));
    s.moveFocus(kRows, {.rows = 1});
    CHECK(s.focus() == id(4));
    CHECK(s.targets(kRows) == std::vector{id(2), id(3)});
}

TEST_CASE("Where cursor and marks are apart, a command acts on the marked rows that the focus is one of") {
    Selection s;
    s.toggle(kRows, id(2));
    s.toggle(kRows, id(3));
    CHECK(s.orFocus().targets(kRows) == std::vector{id(2), id(3)});
}

TEST_CASE("Where the focus is not marked, a command acts on its row alone") {
    Selection s;
    s.toggle(kRows, id(2));
    s.focusRow(kRows, id(5));
    CHECK(s.orFocus().targets(kRows) == std::vector{id(5)});
    CHECK(s.orFocus().focus() == id(5));
}

TEST_CASE("Without a focus a command of the cursor has nothing to act on") {
    CHECK(Selection().orFocus().targets(kRows).empty());
}

}  // namespace
}  // namespace dwso
