#ifndef DWSO_UI_FIELD_HOST_H_
#define DWSO_UI_FIELD_HOST_H_

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

#include "ui/event.h"
#include "ui/text_layout.h"

namespace dwso {

// What a field needs from its surroundings.
class FieldHost {
public:
    virtual ~FieldHost() = default;
    virtual TextSystem& textSystem() = 0;
    virtual std::chrono::steady_clock::time_point now() = 0;
    // No value when the caret does not blink.
    virtual std::optional<std::chrono::milliseconds> caretBlinkInterval() = 0;
    virtual std::optional<std::string> readClipboard() = 0;
    virtual bool writeClipboard(std::string_view text) = 0;
    virtual void requestRedraw() = 0;
    // Tells the input method to end its composition.
    virtual void finishComposition(CompositionEnd how) = 0;
};

}  // namespace dwso

#endif  // DWSO_UI_FIELD_HOST_H_
