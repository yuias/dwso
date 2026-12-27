#include "model/message_json.h"

#include <array>
#include <cstddef>
#include <expected>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "base/error.h"
#include "base/utf.h"
#include "base/uuid.h"
#include "model/json.h"
#include "model/messages.h"

// What may be missing besides the optional members.
template <>
struct glz::meta<dwso::HeaderEdit> {
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr bool requires_key(std::string_view key, bool nullable) {
        return !nullable && key != "clear_referrer" && key != "set_headers" && key != "remove_headers";
    }
};

template <>
struct glz::meta<dwso::request::Add> {
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr bool requires_key(std::string_view key, bool nullable) {
        return !nullable && key != "headers" && key != "immediate" && key != "no_expand";
    }
};

template <>
struct glz::meta<dwso::request::List> {
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr bool requires_key(std::string_view key, bool nullable) { return !nullable && key != "statuses"; }
};

template <>
struct glz::meta<dwso::response::Added> {
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr bool requires_key(std::string_view key, bool nullable) {
        return !nullable && key != "added" && key != "skipped";
    }
};

template <>
struct glz::meta<dwso::response::Tasks> {
    // NOLINTNEXTLINE(readability-identifier-naming)
    static constexpr bool requires_key(std::string_view key, bool nullable) { return !nullable && key != "tasks"; }
};

template <>
struct glz::meta<dwso::WaitOutcome> {
    using enum dwso::WaitOutcome;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            enumerate("completed", Completed, "failed", Failed, "paused", Paused, "removed", Removed, "timeout",
                      Timeout);
};

template <>
struct glz::meta<dwso::ErrorCode> {
    using enum dwso::ErrorCode;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            enumerate("not_found", NotFound, "invalid_input", InvalidInput, "unsupported", Unsupported, "internal",
                      Internal);
};

namespace dwso {

// See the same namespace in queue_file.cpp.
namespace wire {

struct TypeTag {
    std::string type{};
};

struct OpTag {
    std::string op{};
};

// The messages that have a part which is encoded on its own: a task leaves its unset members out, while a message
// writes them as null, and the op of a move is tagged like a message.
struct Move {
    Uuid id{};
    glz::raw_json op{};
};

struct Tasks {
    std::vector<glz::raw_json> tasks{};
};

struct Task {
    glz::raw_json task{};
    bool in_history = false;
};

struct Waited {
    WaitOutcome outcome{};
    std::optional<glz::raw_json> task = std::nullopt;
};

}  // namespace wire

namespace {

// In the order of the types of the variants.
constexpr std::array<std::string_view, std::variant_size_v<MoveOp>> kOpNames{"to_top", "to_bottom", "before", "folder"};
constexpr std::array<std::string_view, std::variant_size_v<Request>> kRequestNames{
        "ping",      "status",         "shutdown",
        "add",       "list",           "get",
        "start",     "pause",          "remove",
        "start_all", "pause_all",      "modify",
        "wait",      "reload_scripts", "set_script_enabled",
        "move",      "priority",       "config_get",
        "config_set"};
constexpr std::array<std::string_view, std::variant_size_v<Response>> kResponseNames{
        "pong", "status", "ok", "added", "tasks", "task", "waited", "value", "error"};

template <class Variant, size_t N>
std::string encodeTagged(std::string_view tag, const std::array<std::string_view, N>& names, const Variant& message);

// Writing to a string has no error to report here.
template <class T>
std::string line(const T& value) {
    return glz::write<json::kCompactWithNulls>(value).value();
}

glz::raw_json taskText(const DownloadTask& task) { return {glz::write<json::kCompact>(task).value()}; }

// The members of a message as an object, without the tag.
template <class T>
std::string members(const T& body) {
    if constexpr (std::is_empty_v<T>) {
        return "{}";
    } else {
        return line(body);
    }
}

std::string members(const request::Move& move) {
    return line(wire::Move{.id = move.id, .op = {encodeTagged("op", kOpNames, move.op)}});
}

std::string members(const response::Tasks& body) {
    wire::Tasks written;
    for (const DownloadTask& task : body.tasks) written.tasks.push_back(taskText(task));
    return line(written);
}

std::string members(const response::Task& body) {
    return line(wire::Task{.task = taskText(body.task), .in_history = body.in_history});
}

std::string members(const response::Waited& body) {
    wire::Waited written{.outcome = body.outcome};
    if (body.task) written.task = taskText(*body.task);
    return line(written);
}

template <class Variant, size_t N>
std::string encodeTagged(std::string_view tag, const std::array<std::string_view, N>& names, const Variant& message) {
    std::string text = std::visit([](const auto& body) { return members(body); }, message);
    // The tag comes first.
    text.insert(1, std::format(R"("{}":"{}"{})", tag, names[message.index()], text.size() > 2 ? "," : ""));
    return text;
}

// Reads the tag first, which may stand anywhere in the object, and then the whole object again as the type it names.
template <class Variant, class Tag, size_t N>
std::expected<Variant, Error> decodeTagged(std::string_view text, std::string_view source, std::string Tag::* tag,
                                           const std::array<std::string_view, N>& names);

template <class T>
std::expected<T, Error> decodeMembers(std::string_view text, std::string_view source) {
    if constexpr (std::is_empty_v<T>) {
        return T{};  // the whole text was checked when the tag was read
    } else if constexpr (std::is_same_v<T, request::Move>) {
        const auto move = json::read<wire::Move>(text, source);
        if (!move) return std::unexpected(move.error());
        auto op = decodeTagged<MoveOp>(move->op.str, source, &wire::OpTag::op, kOpNames);
        if (!op) return std::unexpected(op.error());
        return T{.id = move->id, .op = std::move(*op)};
    } else {
        return json::read<T>(text, source);
    }
}

template <class Variant, class Tag, size_t N>
std::expected<Variant, Error> decodeTagged(std::string_view text, std::string_view source, std::string Tag::* tag,
                                           const std::array<std::string_view, N>& names) {
    const auto read = json::read<Tag>(text, source);
    if (!read) return std::unexpected(read.error());
    const std::string& name = (*read).*tag;

    std::expected<Variant, Error> result =
            std::unexpected(Error{std::format("parse {}: unknown variant `{}`", source, name)});
    const auto take = [&]<size_t I>() {
        if (name != names[I]) return;
        auto body = decodeMembers<std::variant_alternative_t<I, Variant>>(text, source);
        if (body) {
            result = Variant(std::in_place_index<I>, std::move(*body));
        } else {
            result = std::unexpected(body.error());
        }
    };
    [&]<size_t... I>(std::index_sequence<I...>) {
        (take.template operator()<I>(), ...);
    }(std::make_index_sequence<N>());
    return result;
}

template <class Variant, size_t N>
std::expected<Variant, Error> decodeLine(std::string_view line, std::string_view source,
                                         const std::array<std::string_view, N>& names) {
    const std::string text = isUtf8(line) ? std::string(line) : toUtf8(toUtf16(line));
    return decodeTagged<Variant>(trimWhiteSpace(text), source, &wire::TypeTag::type, names);
}

}  // namespace

std::string encodeRequest(const Request& request) { return encodeTagged("type", kRequestNames, request); }

std::expected<Request, Error> decodeRequest(std::string_view line) {
    return decodeLine<Request>(line, "request", kRequestNames);
}

std::string encodeResponse(const Response& response) { return encodeTagged("type", kResponseNames, response); }

std::expected<Response, Error> decodeResponse(std::string_view line) {
    return decodeLine<Response>(line, "response", kResponseNames);
}

std::string_view requestType(const Request& request) { return kRequestNames[request.index()]; }

std::string_view responseType(const Response& response) { return kResponseNames[response.index()]; }

}  // namespace dwso
