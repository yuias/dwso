#ifndef DWSO_TOOLS_GENERATE_LOOK_CSS_H_
#define DWSO_TOOLS_GENERATE_LOOK_CSS_H_

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

#include "source_error.h"

// The tokens of tokens.css and the header of them.

namespace dwso::look {

struct Srgb {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    float a = 1;

    bool operator==(const Srgb&) const = default;
};

// The names are those of the header: without `--`, with `_` for `-`.
struct SizeToken {
    std::string name;
    float px = 0;
};

struct ColorToken {
    std::string name;
    Srgb color;
};

struct ShadowToken {
    std::string name;
    float x = 0;
    float y = 0;
    float blur = 0;
    Srgb color;
};

struct PaletteTokens {
    std::vector<ColorToken> colors;
    std::vector<ShadowToken> shadows;
};

struct Tokens {
    std::vector<SizeToken> comfortable;  // the px tokens of `:root`
    std::vector<SizeToken> compact;      // the same, with those of the density block in their place
    PaletteTokens dark;
    PaletteTokens light;  // the names and order of `dark`
};

// Takes the four blocks of tokens.css with their `--name: value;` lines. The fonts and weights of `:root` are left
// out. Anything else that is not a size in px, a colour in oklch or a shadow is an error. `file` names it.
std::expected<Tokens, SourceError> parseTokens(std::string_view css, std::string_view file);

std::string tokensHeader(const Tokens& tokens);

}  // namespace dwso::look

#endif  // DWSO_TOOLS_GENERATE_LOOK_CSS_H_
