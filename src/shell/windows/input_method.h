#ifndef DWSO_SHELL_WINDOWS_INPUT_METHOD_H_
#define DWSO_SHELL_WINDOWS_INPUT_METHOD_H_

#include <windows.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ui/event.h"

namespace dwso {

// What the window needs from the input method. Tests replace the implementation on IMM32.
class InputContext {
public:
    virtual ~InputContext() = default;
    virtual std::u16string result() = 0;
    virtual std::u16string composition() = 0;
    // ATTR_*, one for each UTF-16 unit of the composition.
    virtual std::vector<uint8_t> attributes() = 0;
    // The boundaries of the clauses, in UTF-16 units.
    virtual std::vector<uint32_t> clauses() = 0;
    virtual int cursor() = 0;  // in UTF-16 units
    virtual void finish(CompositionEnd how) = 0;
    // The area is TextField::compositionRect() in client pixels. The candidate window goes below it and does not
    // cover it.
    virtual void setPosition(RECT area) = 0;
    virtual void setEnabled(bool enabled) = 0;
};

class ImmInputContext final : public InputContext {
public:
    explicit ImmInputContext(HWND window) : window_(window) {}

    std::u16string result() override;
    std::u16string composition() override;
    std::vector<uint8_t> attributes() override;
    std::vector<uint32_t> clauses() override;
    int cursor() override;
    void finish(CompositionEnd how) override;
    void setPosition(RECT area) override;
    void setEnabled(bool enabled) override;

private:
    HWND window_;
};

// The composition that the data of IMM32 describe. Offsets and lengths that do not fit the text are tolerated.
Composition toComposition(std::u16string_view text, std::span<const uint8_t> attributes,
                          std::span<const uint32_t> clauses, int cursor);

}  // namespace dwso

#endif  // DWSO_SHELL_WINDOWS_INPUT_METHOD_H_
