#ifndef DWSO_MODEL_JSON_H_
#define DWSO_MODEL_JSON_H_

// How glaze reads and writes the JSON of model. Private to model: only its
// .cpp files include this, and cli/report_json.cpp, which prints the records with the same rules.

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <string>
#include <string_view>

#include <glaze/glaze.hpp>

#include "base/error.h"
#include "base/time.h"
#include "base/utf.h"
#include "base/uuid.h"
#include "model/task.h"

namespace dwso::json {

// The options that glz::opts does not have as members.
struct Options : glz::opts {
    bool validate_skipped = true;  // the value of an unknown key must be valid JSON
    bool validate_trailing_whitespace = true;
    bool escape_control_characters = true;  // else a control character is written so that it cannot be read again
    uint8_t indentation_width = 2;
};

inline constexpr Options kRead = [] {
    Options options{};
    options.null_terminated = false;  // the text is a view
    options.error_on_unknown_keys = false;
    options.error_on_missing_keys = true;
    return options;
}();

// One line, without the unset members.
inline constexpr Options kCompact{};

// One line, with the unset members as null.
inline constexpr Options kCompactWithNulls = [] {
    Options options{};
    options.skip_null_members = false;
    return options;
}();

// Indented by 2, without the unset members.
inline constexpr Options kPretty = [] {
    Options options{};
    options.prettify = true;
    return options;
}();

// Reads a whole text. An error says `parse <source>`, what is wrong, and where.
template <class T>
std::expected<T, Error> read(std::string_view text, std::string_view source) {
    // Checked here, because glaze does not look into all of the text.
    if (!isUtf8(text)) return std::unexpected(Error{std::format("parse {}: the text is not UTF-8", source)});

    T value{};
    glz::error_ctx error = glz::read<kRead>(value, text);
    if (!error) {
        // That read does not check the keys that it does not know, so the text is read once more as a whole.
        glz::skip all{};
        error = glz::read<kRead>(all, text);
        if (!error) return value;
    }

    const std::string_view before = text.substr(0, std::min(error.count, text.size()));
    const size_t line_start = before.rfind('\n') + 1;  // 0 without a line feed
    const size_t line = static_cast<size_t>(std::ranges::count(before, '\n')) + 1;
    size_t column = 1;
    for (size_t pos = line_start; pos < before.size(); ++column) decodeUtf8(before, pos);
    std::string what = glz::format_error(error.ec);
    if (!error.custom_error_message.empty()) what += std::format(" {}", error.custom_error_message);
    return std::unexpected(Error{std::format("parse {}: {} at line {} column {}", source, what, line, column)});
}

}  // namespace dwso::json

template <>
struct glz::from<glz::JSON, dwso::Uuid> {
    template <auto Opts>
    static void op(dwso::Uuid& value, is_context auto&& ctx, auto&& it, auto end) {
        std::string text;
        parse<JSON>::op<Opts>(text, ctx, it, end);
        if (bool(ctx.error)) return;
        const auto uuid = dwso::Uuid::parse(text);
        if (!uuid) {
            ctx.error = error_code::syntax_error;
            ctx.custom_error_message = "invalid UUID";
            return;
        }
        value = *uuid;
    }
};

template <>
struct glz::to<glz::JSON, dwso::Uuid> {
    template <auto Opts>
    static void op(const dwso::Uuid& value, is_context auto&& ctx, auto&&... args) noexcept {
        serialize<JSON>::op<Opts>(value.text(), ctx, args...);
    }
};

// These also take the place of the way glaze reads and writes a std::chrono time.
template <>
struct glz::from<glz::JSON, dwso::Timestamp> {
    template <auto Opts>
    static void op(dwso::Timestamp& value, is_context auto&& ctx, auto&& it, auto end) {
        std::string text;
        parse<JSON>::op<Opts>(text, ctx, it, end);
        if (bool(ctx.error)) return;
        const auto time = dwso::parseTimestamp(text);
        if (!time) {
            ctx.error = error_code::syntax_error;
            ctx.custom_error_message = "invalid time";
            return;
        }
        value = *time;
    }
};

template <>
struct glz::to<glz::JSON, dwso::Timestamp> {
    template <auto Opts>
    static void op(const dwso::Timestamp& value, is_context auto&& ctx, auto&&... args) noexcept {
        serialize<JSON>::op<Opts>(dwso::formatTimestamp(value), ctx, args...);
    }
};

template <>
struct glz::meta<dwso::LogLevel> {
    using enum dwso::LogLevel;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            enumerate("info", Info, "warn", Warn, "error", Error);
};

template <>
struct glz::meta<dwso::DownloadStatus> {
    using enum dwso::DownloadStatus;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            enumerate("pending", Pending, "downloading", Downloading, "paused", Paused, "completed", Completed, "error",
                      Error, "deleted", Deleted);
};

// An unset optional member may be missing, and so may these two.
template <>
struct glz::meta<dwso::DownloadTask> {
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr bool requires_key(std::string_view key, bool nullable) {
        return !nullable && key != "headers" && key != "logs";
    }
};

#endif  // DWSO_MODEL_JSON_H_
