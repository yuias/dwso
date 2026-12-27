#ifndef DWSO_TOOLS_GENERATE_LOOK_SOURCE_ERROR_H_
#define DWSO_TOOLS_GENERATE_LOOK_SOURCE_ERROR_H_

#include <cstddef>
#include <format>
#include <string>
#include <string_view>

namespace dwso::look {

// What of an input cannot be turned into a header.
struct SourceError {
    std::string file;
    size_t line = 0;
    std::string message;

    // The form in which compilers name a place, so that editors can open it.
    std::string text() const { return std::format("{}:{}: error: {}", file, line, message); }
};

// The line of the character at `pos`, from 1.
inline size_t lineOf(std::string_view text, size_t pos) {
    size_t line = 1;
    for (size_t i = 0; i < pos && i < text.size(); ++i) line += text[i] == '\n' ? 1 : 0;
    return line;
}

// As a float literal of C++.
inline std::string floatLiteral(float value) {
    std::string text = std::format("{}", value);
    if (text.find_first_of(".e") == std::string::npos) text += ".0";
    return text + 'F';
}

}  // namespace dwso::look

#endif  // DWSO_TOOLS_GENERATE_LOOK_SOURCE_ERROR_H_
