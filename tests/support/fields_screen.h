#ifndef DWSO_TESTS_SUPPORT_FIELDS_SCREEN_H_
#define DWSO_TESTS_SUPPORT_FIELDS_SCREEN_H_

#include <chrono>
#include <deque>
#include <optional>
#include <string_view>

#include "ui/screen.h"
#include "ui/text_field.h"

// A screen of nothing but text fields, for the tests of the window and for the trial of the field.

namespace dwso {

class FieldsScreen : public Screen {
public:
    explicit FieldsScreen(WindowHost& host) : host_(host) {}

    // Tab moves through the fields in the order in which they were added.
    TextField& add(const Rect& bounds);

    void draw(Canvas& canvas, Rect window) override;
    void pointerMove(Point at) override;
    void pointerLeave() override;
    void pointerDown(Button button, const PointerEvent& event) override;
    void pointerUp(Button button, Point at) override;
    void captureLost() override;
    void wheel(const WheelEvent& /*event*/) override {}
    bool keyDown(const KeyEvent& event) override;
    TextField* focusedField() override { return focus_; }
    void typed(std::string_view /*text*/) override {}
    CursorKind cursorAt(Point at) const override;
    // The focus stays on its field while the window is not in use.
    void setShellState(const ShellState& state) override;
    void setSystemDark(bool dark) override { dark_ = dark; }
    bool isDark() const override { return dark_; }
    void fontsChanged() override {}
    void requestClose() override { host_.closeWindow(); }
    std::optional<std::chrono::milliseconds> untilNextFrame() const override;
    const TitleZones& titleZones() const override { return zones_; }
    bool menuOpen() const override { return false; }
    void menuKey() override {}
    bool acceptsDrop() const override { return false; }
    void dragOver(Point /*at*/) override {}
    void dragLeave() override {}
    void drop(Point /*at*/, DroppedData /*data*/) override {}
    void trayCommand(TrayCommand /*command*/) override {}

private:
    TextField* fieldAt(Point at);
    // Completed while the field still has the focus, so that the typed text is not lost.
    void blur();
    void focus(TextField* field);
    void moveFocus(bool backward);

    WindowHost& host_;
    std::deque<TextField> fields_;  // a deque, because the fields stay where they are when one is added
    TextField* focus_ = nullptr;
    bool active_ = true;
    bool dark_ = true;
    TitleZones zones_;
};

}  // namespace dwso

#endif  // DWSO_TESTS_SUPPORT_FIELDS_SCREEN_H_
