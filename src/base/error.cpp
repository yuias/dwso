#include "base/error.h"

#include <format>
#include <string>
#include <system_error>

namespace dwso {

std::string errorText(const std::error_code& code) {
    // std::system_category().message() is avoided because it returns text in the ANSI code page, which is not UTF-8.
    // A number without a generic condition therefore has no text of its own.
    const std::error_condition condition = code.default_error_condition();
    const std::string text = condition.category() == std::generic_category() ? condition.message() : "unknown error";
    return std::format("{} (os error {})", text, code.value());
}

}  // namespace dwso
