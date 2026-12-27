#include "css.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace dwso::look {
namespace {

constexpr std::string_view kSpaces = " \t\r\n";

struct Declaration {
    std::string name;  // with `--`
    std::string_view value;
    size_t line = 0;
};

struct Blocks {
    std::vector<Declaration> root;
    std::vector<Declaration> compact;
    std::vector<Declaration> dark;
    std::vector<Declaration> light;
    size_t light_line = 1;  // where the block of the light theme begins
};

std::string_view trimmed(std::string_view text) {
    const size_t first = text.find_first_not_of(kSpaces);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(kSpaces) - first + 1);
}

// The words of a value, which blanks separate, with `oklch(...)` as one.
std::vector<std::string_view> words(std::string_view text) {
    std::vector<std::string_view> found;
    int depth = 0;
    size_t start = std::string_view::npos;
    for (size_t i = 0; i <= text.size(); ++i) {
        const bool blank = i == text.size() || (depth == 0 && kSpaces.contains(text[i]));
        if (blank) {
            if (start != std::string_view::npos) found.push_back(text.substr(start, i - start));
            start = std::string_view::npos;
            continue;
        }
        if (start == std::string_view::npos) start = i;
        if (text[i] == '(') ++depth;
        if (text[i] == ')') --depth;
    }
    return found;
}

std::optional<double> number(std::string_view text) {
    double value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}

std::optional<float> pixels(std::string_view text) {
    if (!text.ends_with("px")) return std::nullopt;
    const auto value = number(text.substr(0, text.size() - 2));
    if (!value) return std::nullopt;
    return static_cast<float>(*value);
}

// OKLCH to OKLab to linear sRGB to sRGB, as CSS Color 4 defines. A value outside the gamut is clipped.
Srgb toSrgb(double lightness, double chroma, double hue, double alpha) {
    const double angle = hue * std::numbers::pi / 180.0;
    const double a = chroma * std::cos(angle);
    const double b = chroma * std::sin(angle);
    const double l = std::pow(lightness + 0.3963377774 * a + 0.2158037573 * b, 3);
    const double m = std::pow(lightness - 0.1055613458 * a - 0.0638541728 * b, 3);
    const double s = std::pow(lightness - 0.0894841775 * a - 1.2914855480 * b, 3);
    const auto byte = [](double linear) {
        const double value = std::clamp(linear, 0.0, 1.0);
        const double encoded = value <= 0.0031308 ? 12.92 * value : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
        return static_cast<uint8_t>(std::lround(std::clamp(encoded, 0.0, 1.0) * 255.0));
    };
    return {.r = byte(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s),
            .g = byte(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s),
            .b = byte(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s),
            .a = static_cast<float>(alpha)};
}

// `oklch(L C H)` or `oklch(L C H / A)`, with plain numbers.
std::optional<Srgb> color(std::string_view text) {
    constexpr std::string_view kStart = "oklch(";
    if (!text.starts_with(kStart) || !text.ends_with(')')) return std::nullopt;
    const std::vector<std::string_view> parts = words(text.substr(kStart.size(), text.size() - kStart.size() - 1));
    const bool translucent = parts.size() == 5 && parts[3] == "/";
    if (parts.size() != 3 && !translucent) return std::nullopt;
    const auto lightness = number(parts[0]);
    const auto chroma = number(parts[1]);
    const auto hue = number(parts[2]);
    const auto alpha = translucent ? number(parts[4]) : std::optional(1.0);
    if (!lightness || !chroma || !hue || !alpha) return std::nullopt;
    return toSrgb(*lightness, *chroma, *hue, *alpha);
}

// `<x>px <y>px <blur>px oklch(...)`
std::optional<ShadowToken> shadow(std::string_view text) {
    const std::vector<std::string_view> parts = words(text);
    if (parts.size() != 4) return std::nullopt;
    const auto x = pixels(parts[0]);
    const auto y = pixels(parts[1]);
    const auto blur = pixels(parts[2]);
    const auto ink = color(parts[3]);
    if (!x || !y || !blur || !ink) return std::nullopt;
    return ShadowToken{.name = {}, .x = *x, .y = *y, .blur = *blur, .color = *ink};
}

class Parser {
public:
    Parser(std::string_view css, std::string_view file) : file_(file), text_(css) {}

    std::expected<Blocks, SourceError> blocks() {
        if (auto failed = removeComments()) return std::unexpected(std::move(*failed));
        Blocks found;
        for (size_t pos = text_.find_first_not_of(kSpaces); pos != std::string::npos;
             pos = text_.find_first_not_of(kSpaces, pos)) {
            const size_t open = text_.find('{', pos);
            if (open == std::string::npos) return std::unexpected(error(pos, "a block without `{`"));
            const std::string_view selector = trimmed(std::string_view(text_).substr(pos, open - pos));
            std::vector<Declaration>* into = nullptr;
            if (selector == ":root") into = &found.root;
            if (selector == ":root[data-density='compact']") into = &found.compact;
            if (selector == ":root[data-theme='dark']") into = &found.dark;
            if (selector == ":root[data-theme='light']") {
                into = &found.light;
                found.light_line = lineOf(text_, pos);
            }
            if (!into) return std::unexpected(error(pos, std::format("unknown block `{}`", selector)));
            const auto end = declarations(open + 1, *into);
            if (!end) return std::unexpected(end.error());
            pos = *end;
        }
        return found;
    }

    SourceError errorAt(size_t line, std::string message) const {
        return {.file = std::string(file_), .line = line, .message = std::move(message)};
    }

private:
    SourceError error(size_t pos, std::string message) const { return errorAt(lineOf(text_, pos), std::move(message)); }

    // The line feeds stay, so that the lines keep their numbers.
    std::optional<SourceError> removeComments() {
        for (size_t open = text_.find("/*"); open != std::string::npos; open = text_.find("/*", open)) {
            const size_t close = text_.find("*/", open + 2);
            if (close == std::string::npos) return error(open, "a comment without an end");
            for (size_t i = open; i < close + 2; ++i) {
                if (text_[i] != '\n') text_[i] = ' ';
            }
        }
        return std::nullopt;
    }

    // The position after the `}` of the block that begins at `pos`.
    std::expected<size_t, SourceError> declarations(size_t pos, std::vector<Declaration>& into) const {
        for (;;) {
            pos = text_.find_first_not_of(kSpaces, pos);
            if (pos == std::string::npos) return std::unexpected(error(text_.size(), "a block without `}`"));
            if (text_[pos] == '}') return pos + 1;
            const size_t end = text_.find_first_of(";{}", pos);
            const size_t colon = text_.find(':', pos);
            if (end == std::string::npos || text_[end] != ';' || colon > end || !text_.substr(pos).starts_with("--")) {
                return std::unexpected(error(pos, "not a `--name: value;` line"));
            }
            Declaration declaration{.name = std::string(trimmed(std::string_view(text_).substr(pos, colon - pos))),
                                    .value = trimmed(std::string_view(text_).substr(colon + 1, end - colon - 1)),
                                    .line = lineOf(text_, pos)};
            if (declaration.name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") != std::string::npos) {
                return std::unexpected(error(pos, std::format("unknown token name `{}`", declaration.name)));
            }
            if (std::ranges::contains(into, declaration.name, &Declaration::name)) {
                return std::unexpected(error(pos, std::format("`{}` is written twice", declaration.name)));
            }
            into.push_back(std::move(declaration));
            pos = end + 1;
        }
    }

    std::string_view file_;
    std::string text_;
};

std::string identifier(std::string_view name) {
    std::string result(name.substr(2));
    std::ranges::replace(result, '-', '_');
    return result;
}

std::string colorLiteral(const Srgb& color) {
    return std::format("Color{{.r = {}.0F / 255, .g = {}.0F / 255, .b = {}.0F / 255, .a = {}}}", color.r, color.g,
                       color.b, floatLiteral(color.a));
}

}  // namespace

std::expected<Tokens, SourceError> parseTokens(std::string_view css, std::string_view file) {
    Parser parser(css, file);
    const auto blocks = parser.blocks();
    if (!blocks) return std::unexpected(blocks.error());

    const auto unknown = [&parser](const Declaration& declaration) {
        return std::unexpected(parser.errorAt(
                declaration.line, std::format("unknown value of `{}`: `{}`", declaration.name, declaration.value)));
    };

    Tokens tokens;
    for (const Declaration& declaration : blocks->root) {
        // The program has its own defaults for these.
        if (declaration.name.starts_with("--font-") || declaration.name.starts_with("--weight-")) continue;
        const auto px = pixels(declaration.value);
        if (!px) return unknown(declaration);
        tokens.comfortable.push_back({.name = identifier(declaration.name), .px = *px});
    }

    tokens.compact = tokens.comfortable;
    for (const Declaration& declaration : blocks->compact) {
        const auto px = pixels(declaration.value);
        if (!px) return unknown(declaration);
        const auto size = std::ranges::find(tokens.compact, identifier(declaration.name), &SizeToken::name);
        if (size == tokens.compact.end()) {
            return std::unexpected(
                    parser.errorAt(declaration.line, std::format("`{}` is not a size of `:root`", declaration.name)));
        }
        size->px = *px;
    }

    for (const Declaration& declaration : blocks->dark) {
        if (declaration.name.starts_with("--shadow-")) {
            auto found = shadow(declaration.value);
            if (!found) return unknown(declaration);
            found->name = identifier(declaration.name);
            tokens.dark.shadows.push_back(std::move(*found));
        } else {
            const auto found = color(declaration.value);
            if (!found) return unknown(declaration);
            tokens.dark.colors.push_back({.name = identifier(declaration.name), .color = *found});
        }
    }

    // The light theme has the names of the dark one, and is read in the order of that one.
    for (const Declaration& declaration : blocks->light) {
        if (!std::ranges::contains(blocks->dark, declaration.name, &Declaration::name)) {
            return std::unexpected(
                    parser.errorAt(declaration.line, std::format("`{}` is not in the dark theme", declaration.name)));
        }
    }
    for (const Declaration& dark : blocks->dark) {
        const auto light = std::ranges::find(blocks->light, dark.name, &Declaration::name);
        if (light == blocks->light.end()) {
            return std::unexpected(
                    parser.errorAt(blocks->light_line, std::format("the light theme has no `{}`", dark.name)));
        }
        if (dark.name.starts_with("--shadow-")) {
            auto found = shadow(light->value);
            if (!found) return unknown(*light);
            found->name = identifier(dark.name);
            tokens.light.shadows.push_back(std::move(*found));
        } else {
            const auto found = color(light->value);
            if (!found) return unknown(*light);
            tokens.light.colors.push_back({.name = identifier(dark.name), .color = *found});
        }
    }
    return tokens;
}

std::string tokensHeader(const Tokens& tokens) {
    std::string out =
            "// Generated from tokens.css by generate_look during the build.\n"
            "#ifndef DWSO_UI_LOOK_TOKENS_H_\n"
            "#define DWSO_UI_LOOK_TOKENS_H_\n\n"
            "#include \"ui/geometry.h\"\n"
            "#include \"ui/look_types.h\"\n\n"
            "namespace dwso::tokens {\n\n"
            "struct Sizes {\n";
    const auto line = std::back_inserter(out);
    for (const SizeToken& size : tokens.comfortable) std::format_to(line, "    float {};\n", size.name);
    out += "};\n\n";

    for (const auto& [name, sizes] : {std::pair{"kComfortable", &tokens.comfortable}, {"kCompact", &tokens.compact}}) {
        std::format_to(line, "inline constexpr Sizes {}{{\n", name);
        for (const SizeToken& size : *sizes) {
            std::format_to(line, "        .{} = {},\n", size.name, floatLiteral(size.px));
        }
        out += "};\n\n";
    }

    out += "struct Palette {\n";
    for (const ColorToken& color : tokens.dark.colors) std::format_to(line, "    Color {};\n", color.name);
    for (const ShadowToken& shadow : tokens.dark.shadows) std::format_to(line, "    Shadow {};\n", shadow.name);
    out += "};\n\n";

    for (const auto& [name, palette] : {std::pair{"kDark", &tokens.dark}, {"kLight", &tokens.light}}) {
        std::format_to(line, "inline constexpr Palette {}{{\n", name);
        for (const ColorToken& color : palette->colors) {
            std::format_to(line, "        .{} = {},\n", color.name, colorLiteral(color.color));
        }
        for (const ShadowToken& shadow : palette->shadows) {
            std::format_to(line, "        .{} = Shadow{{.x = {}, .y = {}, .blur = {}, .color = {}}},\n", shadow.name,
                           floatLiteral(shadow.x), floatLiteral(shadow.y), floatLiteral(shadow.blur),
                           colorLiteral(shadow.color));
        }
        out += "};\n\n";
    }

    out += "}  // namespace dwso::tokens\n\n#endif  // DWSO_UI_LOOK_TOKENS_H_\n";
    return out;
}

}  // namespace dwso::look
