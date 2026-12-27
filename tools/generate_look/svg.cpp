#include "svg.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace dwso::look {
namespace {

constexpr std::string_view kSpaces = " \t\r\n";
constexpr float kPlainLine = 1.5F;        // of an element without `stroke-width`, as the style of the mock sets it
constexpr float kCircle = 0.5522847498F;  // the control points of a cubic quarter circle, in radii

struct Tag {
    std::string_view name;  // with `/` in front for an end tag
    std::map<std::string_view, std::string_view> attributes;
};

// The tag that starts at `pos`, which holds `<`. Moves `pos` behind it. Nothing when it is not written as
// `<name attribute="value" .../>`.
std::optional<Tag> readTag(std::string_view text, size_t& pos) {
    const size_t name_end = text.find_first_of(" \t\r\n/>", pos + 2);
    if (name_end == std::string_view::npos) return std::nullopt;
    Tag tag{.name = text.substr(pos + 1, name_end - pos - 1), .attributes = {}};
    size_t at = name_end;
    for (;;) {
        at = text.find_first_not_of(kSpaces, at);
        if (at == std::string_view::npos) return std::nullopt;
        if (text[at] == '>') break;
        if (text.substr(at).starts_with("/>")) {
            ++at;
            break;
        }
        const size_t equals = text.find("=\"", at);
        if (equals == std::string_view::npos) return std::nullopt;
        const size_t quote = text.find('"', equals + 2);
        if (quote == std::string_view::npos) return std::nullopt;
        tag.attributes.emplace(text.substr(at, equals - at), text.substr(equals + 2, quote - equals - 2));
        at = quote + 1;
    }
    pos = at + 1;
    return tag;
}

std::optional<float> number(std::string_view text) {
    float value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}

// Collects the steps of one shape.
class Outline {
public:
    void move(Point to) {
        add(PathStep::Move, {to});
        start_ = to;
        closed_ = false;
    }
    void line(Point to) {
        reopen();
        add(PathStep::Line, {to});
    }
    void cubic(Point first, Point second, Point to) {
        reopen();
        add(PathStep::Cubic, {first, second, to});
    }
    void close() {
        shape_.steps.push_back(PathStep::Close);
        at_ = start_;
        closed_ = true;
    }

    // An elliptic arc from the current point, as the implementation notes of SVG define it, in quarters or less.
    void arc(float radius_x, float radius_y, float rotation, bool large, bool sweep, Point to) {
        if (to.x == at_.x && to.y == at_.y) return;
        double rx = std::abs(radius_x);
        double ry = std::abs(radius_y);
        if (rx == 0 || ry == 0) return line(to);
        const double phi = rotation * std::numbers::pi / 180.0;
        const double cos = std::cos(phi);
        const double sin = std::sin(phi);
        const double half_x = (at_.x - to.x) / 2.0;
        const double half_y = (at_.y - to.y) / 2.0;
        const double x = cos * half_x + sin * half_y;
        const double y = -sin * half_x + cos * half_y;
        // Radii that are too small to reach the end are scaled up.
        if (const double short_by = x * x / (rx * rx) + y * y / (ry * ry); short_by > 1) {
            rx *= std::sqrt(short_by);
            ry *= std::sqrt(short_by);
        }
        const double divisor = rx * rx * y * y + ry * ry * x * x;
        double factor = std::sqrt(std::max(0.0, (rx * rx * ry * ry - divisor) / divisor));
        if (large == sweep) factor = -factor;
        const double cx = factor * rx * y / ry;
        const double cy = -factor * ry * x / rx;
        const double center_x = cos * cx - sin * cy + (at_.x + to.x) / 2.0;
        const double center_y = sin * cx + cos * cy + (at_.y + to.y) / 2.0;
        const double start = std::atan2((y - cy) / ry, (x - cx) / rx);
        double turn = std::atan2((-y - cy) / ry, (-x - cx) / rx) - start;
        if (!sweep && turn > 0) turn -= 2 * std::numbers::pi;
        if (sweep && turn < 0) turn += 2 * std::numbers::pi;

        const int count = std::max(1, static_cast<int>(std::ceil(std::abs(turn) / (std::numbers::pi / 2) - 1e-6)));
        const double step = turn / count;
        const double reach = 4.0 / 3.0 * std::tan(step / 4);
        const auto point = [&](double along_x, double along_y) {
            return Point{.x = static_cast<float>(center_x + cos * along_x - sin * along_y),
                         .y = static_cast<float>(center_y + sin * along_x + cos * along_y)};
        };
        for (int i = 0; i < count; ++i) {
            const double from = start + step * i;
            const double until = from + step;
            const Point first = point(rx * (std::cos(from) - reach * std::sin(from)),
                                      ry * (std::sin(from) + reach * std::cos(from)));
            const Point second = point(rx * (std::cos(until) + reach * std::sin(until)),
                                       ry * (std::sin(until) - reach * std::cos(until)));
            // The last curve ends at the point that was written, not at one that was computed.
            cubic(first, second, i + 1 == count ? to : point(rx * std::cos(until), ry * std::sin(until)));
        }
    }

    Point at() const { return at_; }
    IconShape take(float width) {
        shape_.line = width;
        return std::move(shape_);
    }

private:
    // A drawing command after a close starts again where the closed figure started.
    void reopen() {
        if (closed_) move(start_);
    }
    void add(PathStep step, std::initializer_list<Point> points) {
        shape_.steps.push_back(step);
        shape_.points.insert(shape_.points.end(), points);
        at_ = *std::prev(points.end());
    }

    IconShape shape_{};
    Point at_{};
    Point start_{};
    bool closed_ = false;
};

// The `d` of a path into the outline; the message of the failure else.
std::expected<void, std::string> drawPath(std::string_view data, Outline& outline) {
    size_t pos = 0;
    const auto skip = [&] {
        while (pos < data.size() && (kSpaces.contains(data[pos]) || data[pos] == ',')) ++pos;
    };
    const auto next_is_number = [&] {
        skip();
        return pos < data.size() && std::string_view("0123456789.-+").contains(data[pos]);
    };
    bool failed = false;
    const auto read = [&] {
        skip();
        if (pos < data.size() && data[pos] == '+') ++pos;
        float value = 0;
        const auto [end, error] = std::from_chars(data.data() + pos, data.data() + data.size(), value);
        failed = failed || error != std::errc{} || !std::isfinite(value);
        pos = static_cast<size_t>(end - data.data());
        return value;
    };
    // A flag of an arc is one character, which what follows need not be separated from.
    const auto flag = [&] {
        skip();
        if (pos >= data.size() || (data[pos] != '0' && data[pos] != '1')) {
            failed = true;
            return false;
        }
        return data[pos++] == '1';
    };

    char previous = 0;
    std::optional<Point> control;  // the second one of the cubic curve before
    for (;;) {
        skip();
        if (pos == data.size()) return {};
        char command = data[pos];
        // Numbers without a command repeat the one before; those after a move are lines.
        if (next_is_number() && previous != 0 && previous != 'Z' && previous != 'z') {
            command = previous == 'M' ? 'L' : previous == 'm' ? 'l' : previous;
        } else {
            ++pos;
        }
        if (previous == 0 && command != 'M' && command != 'm') return std::unexpected("a path starts with M");

        const bool relative = command >= 'a' && command <= 'z';
        const Point base = relative ? outline.at() : Point{};
        const auto point = [&] {
            const float x = read();
            const float y = read();
            return Point{.x = base.x + x, .y = base.y + y};
        };
        std::optional<Point> second_control;
        switch (relative ? static_cast<char>(command - 'a' + 'A') : command) {
            case 'M': outline.move(point()); break;
            case 'L': outline.line(point()); break;
            case 'H': outline.line({.x = base.x + read(), .y = outline.at().y}); break;
            case 'V': outline.line({.x = outline.at().x, .y = base.y + read()}); break;
            case 'C': {
                const Point first = point();
                second_control = point();
                outline.cubic(first, *second_control, point());
                break;
            }
            case 'S': {
                const Point at = outline.at();
                // Mirrors the control point of the curve before; without one, the current point is it.
                const Point first = control ? Point{.x = 2 * at.x - control->x, .y = 2 * at.y - control->y} : at;
                second_control = point();
                outline.cubic(first, *second_control, point());
                break;
            }
            case 'A': {
                const float rx = read();
                const float ry = read();
                const float rotation = read();
                const bool large = flag();
                const bool sweep = flag();
                const Point to = point();
                if (!failed) outline.arc(rx, ry, rotation, large, sweep, to);
                break;
            }
            case 'Z': outline.close(); break;
            default: return std::unexpected(std::format("unknown path command `{}`", command));
        }
        if (failed) return std::unexpected(std::format("a number is missing after `{}`", command));
        control = second_control;
        previous = command;
    }
}

void drawRect(float x, float y, float width, float height, float radius, Outline& outline) {
    const float r = std::min({radius, width / 2, height / 2});
    const float right = x + width;
    const float bottom = y + height;
    const float k = r * (1 - kCircle);  // from the corner to a control point
    outline.move({.x = x + r, .y = y});
    outline.line({.x = right - r, .y = y});
    if (r > 0) outline.cubic({.x = right - k, .y = y}, {.x = right, .y = y + k}, {.x = right, .y = y + r});
    outline.line({.x = right, .y = bottom - r});
    if (r > 0)
        outline.cubic({.x = right, .y = bottom - k}, {.x = right - k, .y = bottom}, {.x = right - r, .y = bottom});
    outline.line({.x = x + r, .y = bottom});
    if (r > 0) outline.cubic({.x = x + k, .y = bottom}, {.x = x, .y = bottom - k}, {.x = x, .y = bottom - r});
    outline.line({.x = x, .y = y + r});
    if (r > 0) outline.cubic({.x = x, .y = y + k}, {.x = x + k, .y = y}, {.x = x + r, .y = y});
    outline.close();
}

void drawCircle(float cx, float cy, float r, Outline& outline) {
    const float k = r * kCircle;
    outline.move({.x = cx + r, .y = cy});
    outline.cubic({.x = cx + r, .y = cy + k}, {.x = cx + k, .y = cy + r}, {.x = cx, .y = cy + r});
    outline.cubic({.x = cx - k, .y = cy + r}, {.x = cx - r, .y = cy + k}, {.x = cx - r, .y = cy});
    outline.cubic({.x = cx - r, .y = cy - k}, {.x = cx - k, .y = cy - r}, {.x = cx, .y = cy - r});
    outline.cubic({.x = cx + k, .y = cy - r}, {.x = cx + r, .y = cy - k}, {.x = cx + r, .y = cy});
    outline.close();
}

// An element of a symbol as a shape; the message of the failure else.
std::expected<IconShape, std::string> shapeOf(const Tag& tag) {
    std::vector<std::string_view> required;
    std::vector<std::string_view> optional{"stroke-width"};
    if (tag.name == "path") {
        required = {"d"};
    } else if (tag.name == "rect") {
        required = {"x", "y", "width", "height"};
        optional.push_back("rx");
    } else if (tag.name == "circle") {
        required = {"cx", "cy", "r"};
    } else {
        return std::unexpected(std::format("unknown element `{}`", tag.name));
    }

    std::map<std::string_view, float> values;
    for (const auto& [name, value] : tag.attributes) {
        if (!std::ranges::contains(required, name) && !std::ranges::contains(optional, name)) {
            return std::unexpected(std::format("unknown attribute `{}` of `{}`", name, tag.name));
        }
        if (name == "d") continue;
        const auto parsed = number(value);
        if (!parsed) return std::unexpected(std::format("unknown value of `{}`: `{}`", name, value));
        values.emplace(name, *parsed);
    }
    for (const std::string_view name : required) {
        if (!tag.attributes.contains(name)) return std::unexpected(std::format("`{}` without `{}`", tag.name, name));
    }

    Outline outline;
    if (tag.name == "path") {
        const auto drawn = drawPath(tag.attributes.at("d"), outline);
        if (!drawn) return std::unexpected(drawn.error());
    } else if (tag.name == "rect") {
        drawRect(values["x"], values["y"], values["width"], values["height"], values["rx"], outline);
    } else {
        drawCircle(values["cx"], values["cy"], values["r"], outline);
    }
    return outline.take(values.contains("stroke-width") ? values["stroke-width"] : kPlainLine);
}

// `CloseWindow` for `i-close-window`.
std::optional<std::string> enumerator(std::string_view id) {
    if (!id.starts_with("i-")) return std::nullopt;
    std::string name;
    bool capital = true;
    for (const char c : id.substr(2)) {
        if (c == '-') {
            capital = true;
        } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            name += capital && c >= 'a' ? static_cast<char>(c - 'a' + 'A') : c;
            capital = false;
        } else {
            return std::nullopt;
        }
    }
    if (name.empty() || (name.front() >= '0' && name.front() <= '9')) return std::nullopt;
    return name;
}

}  // namespace

std::expected<std::vector<SpriteIcon>, SourceError> parseSprite(std::string_view html, std::string_view file) {
    std::vector<SpriteIcon> icons;
    for (size_t pos = html.find("<symbol"); pos != std::string_view::npos; pos = html.find("<symbol", pos)) {
        const auto failure = [&](size_t at, std::string message) {
            return std::unexpected(
                    SourceError{.file = std::string(file), .line = lineOf(html, at), .message = std::move(message)});
        };
        const size_t symbol_at = pos;
        const auto symbol = readTag(html, pos);
        if (!symbol) return failure(symbol_at, "a tag that cannot be read");
        if (symbol->attributes.size() != 2 || !symbol->attributes.contains("id") ||
            !symbol->attributes.contains("viewBox") || symbol->attributes.at("viewBox") != "0 0 16 16") {
            return failure(symbol_at, "a symbol has an `id` and the `viewBox` 0 0 16 16");
        }
        const auto name = enumerator(symbol->attributes.at("id"));
        if (!name) return failure(symbol_at, std::format("unknown symbol id `{}`", symbol->attributes.at("id")));
        if (std::ranges::contains(icons, *name, &SpriteIcon::name)) {
            return failure(symbol_at, std::format("the symbol `{}` is written twice", symbol->attributes.at("id")));
        }

        SpriteIcon icon{.name = *name, .shapes = {}};
        for (;;) {
            pos = html.find_first_not_of(kSpaces, pos);
            if (pos == std::string_view::npos) return failure(symbol_at, "a symbol without an end");
            if (html.substr(pos).starts_with("</symbol>")) break;
            const size_t element_at = pos;
            if (html[pos] != '<') return failure(element_at, "text in a symbol");
            const auto element = readTag(html, pos);
            if (!element) return failure(element_at, "a tag that cannot be read");
            auto shape = shapeOf(*element);
            if (!shape) return failure(element_at, std::move(shape.error()));
            icon.shapes.push_back(std::move(*shape));
        }
        icons.push_back(std::move(icon));
    }
    return icons;
}

std::string iconsHeader(std::span<const SpriteIcon> icons) {
    std::string out =
            "// Generated from the sprite of gallery.html by generate_look during the build.\n"
            "#ifndef DWSO_UI_LOOK_ICONS_H_\n"
            "#define DWSO_UI_LOOK_ICONS_H_\n\n"
            "#include <array>\n"
            "#include <cstddef>\n\n"
            "#include \"ui/geometry.h\"\n"
            "#include \"ui/look_types.h\"\n\n"
            "namespace dwso {\n\n"
            "enum class IconName {\n";
    const auto line = std::back_inserter(out);
    for (const SpriteIcon& icon : icons) std::format_to(line, "    {},\n", icon.name);
    out += "};\n\nnamespace icon_data {\n\n";

    for (const SpriteIcon& icon : icons) {
        for (size_t i = 0; i < icon.shapes.size(); ++i) {
            const IconShape& shape = icon.shapes[i];
            std::format_to(line, "inline constexpr std::array<PathStep, {}> k{}Steps{}{{\n", shape.steps.size(),
                           icon.name, i);
            for (const PathStep step : shape.steps) {
                constexpr std::string_view kNames[] = {"Move", "Line", "Cubic", "Close"};
                std::format_to(line, "        PathStep::{},\n", kNames[static_cast<size_t>(step)]);
            }
            std::format_to(line, "}};\ninline constexpr std::array<Point, {}> k{}Points{}{{{{\n", shape.points.size(),
                           icon.name, i);
            for (const Point& point : shape.points) {
                std::format_to(line, "        {{.x = {}, .y = {}}},\n", floatLiteral(point.x), floatLiteral(point.y));
            }
            out += "}};\n";
        }
        std::format_to(line, "inline constexpr std::array<IconPath, {}> k{}Paths{{{{\n", icon.shapes.size(), icon.name);
        for (size_t i = 0; i < icon.shapes.size(); ++i) {
            std::format_to(line, "        {{.steps = k{0}Steps{1}, .points = k{0}Points{1}, .line = {2}}},\n",
                           icon.name, i, floatLiteral(icon.shapes[i].line));
        }
        out += "}};\n\n";
    }

    std::format_to(line,
                   "}}  // namespace icon_data\n\n// By IconName.\ninline constexpr std::array<Icon, {}> kIcons{{{{\n",
                   icons.size());
    for (const SpriteIcon& icon : icons) std::format_to(line, "        {{.paths = icon_data::k{}Paths}},\n", icon.name);
    out += "}};\n\n"
           "constexpr const Icon& iconOf(IconName name) { return kIcons[static_cast<size_t>(name)]; }\n\n"
           "}  // namespace dwso\n\n"
           "#endif  // DWSO_UI_LOOK_ICONS_H_\n";
    return out;
}

}  // namespace dwso::look
