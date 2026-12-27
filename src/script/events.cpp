#include "script/events.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <glaze/glaze.hpp>

#include "base/error.h"

// The names that scripts see.

template <>
struct glz::meta<dwso::BeforeRequestEvent> {
    using T = dwso::BeforeRequestEvent;
    // downloadId is not here: it is left out, not null, when unknown.
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            object("url", &T::url, "headers", &T::headers, "userAgent", &T::user_agent);
};

template <>
struct glz::meta<dwso::HeadersReceivedEvent> {
    using T = dwso::HeadersReceivedEvent;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            object("url", &T::url, "status", &T::status, "headers", &T::headers, "contentLength", &T::content_length,
                   "etag", &T::etag, "lastModified", &T::last_modified, "contentType", &T::content_type);
};

template <>
struct glz::meta<dwso::AuthRequiredEvent> {
    using T = dwso::AuthRequiredEvent;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            object("url", &T::url, "realm", &T::realm, "username", &T::username, "password", &T::password);
};

template <>
struct glz::meta<dwso::CompletedEvent> {
    using T = dwso::CompletedEvent;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            object("url", &T::url, "filename", &T::filename, "savePath", &T::save_path, "newFilename", &T::new_filename,
                   "moveToPath", &T::move_to_path, "size", &T::size, "duration", &T::duration);
};

template <>
struct glz::meta<dwso::ErrorEvent> {
    using T = dwso::ErrorEvent;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            object("url", &T::url, "filename", &T::filename, "error", &T::error, "retryCount", &T::retry_count,
                   "statusCode", &T::status_code);
};

template <>
struct glz::meta<dwso::ProgressEvent> {
    using T = dwso::ProgressEvent;
    static constexpr auto value =  // NOLINT(readability-identifier-naming)
            object("url", &T::url, "filename", &T::filename, "downloaded", &T::downloaded, "total", &T::total, "speed",
                   &T::speed, "percentage", &T::percentage);
};

namespace dwso {
namespace {

struct EventName {
    std::string_view name;
    ScriptEvent event;
};

// The first name of each event is the one that it is called by.
constexpr std::array<EventName, 14> kEventNames{{
        {"beforeRequest", ScriptEvent::BeforeRequest},
        {"onBeforeRequest", ScriptEvent::BeforeRequest},
        {"headersReceived", ScriptEvent::HeadersReceived},
        {"onHeadersReceived", ScriptEvent::HeadersReceived},
        {"authRequired", ScriptEvent::AuthRequired},
        {"onAuthRequired", ScriptEvent::AuthRequired},
        {"completed", ScriptEvent::Completed},
        {"complete", ScriptEvent::Completed},
        {"onCompleted", ScriptEvent::Completed},
        {"error", ScriptEvent::Error},
        {"errorOccurred", ScriptEvent::Error},
        {"onErrorOccurred", ScriptEvent::Error},
        {"progress", ScriptEvent::Progress},
        {"onProgress", ScriptEvent::Progress},
}};

struct WriteOptions : glz::opts {
    bool escape_control_characters = true;  // else a control character makes the text no JSON
};

constexpr WriteOptions kWrite = [] {
    WriteOptions options{};
    options.skip_null_members = false;
    return options;
}();

constexpr glz::opts kRead = [] {
    glz::opts options{};
    options.null_terminated = false;  // the text is a view
    return options;
}();

template <class T>
std::string write(const T& value) {
    // Writing to a string has no error to report here.
    return glz::write<kWrite>(value).value();
}

// JSON has no infinity and no NaN.
std::optional<double> finite(std::optional<double> value) {
    return value && std::isfinite(*value) ? value : std::nullopt;
}

// The members of an object, each still as its text, so that only those that are taken over are read.
using Members = std::map<std::string, glz::raw_json>;

std::expected<Members, Error> membersOf(std::string_view json) {
    Members members;
    if (glz::read<kRead>(members, json)) return std::unexpected(Error{"the event is not an object"});
    return members;
}

// A missing member and null are no value.
std::expected<std::optional<std::string>, Error> optionalText(const Members& members, const std::string& name) {
    const auto found = members.find(name);
    if (found == members.end() || found->second.str == "null") return std::nullopt;
    std::string text;
    if (glz::read<kRead>(text, found->second.str)) {
        return std::unexpected(Error{std::format("{} is not a string", name)});
    }
    return text;
}

}  // namespace

std::optional<ScriptEvent> scriptEventOf(std::string_view name) {
    const auto found = std::ranges::find(kEventNames, name, &EventName::name);
    if (found == kEventNames.end()) return std::nullopt;
    return found->event;
}

std::string_view scriptEventName(ScriptEvent event) {
    return std::ranges::find(kEventNames, event, &EventName::event)->name;
}

std::string encodeEvent(const BeforeRequestEvent& event) {
    std::string json = write(event);
    if (event.download_id) {
        json.pop_back();  // the closing brace
        json += std::format(R"(,"downloadId":{}}})", write(*event.download_id));
    }
    return json;
}

std::string encodeEvent(const HeadersReceivedEvent& event) { return write(event); }

std::string encodeEvent(const AuthRequiredEvent& event) { return write(event); }

std::string encodeEvent(const CompletedEvent& event) {
    CompletedEvent sent = event;
    sent.duration = finite(event.duration);
    return write(sent);
}

std::string encodeEvent(const ErrorEvent& event) { return write(event); }

std::string encodeEvent(const ProgressEvent& event) {
    ProgressEvent sent = event;
    sent.speed = finite(event.speed);
    sent.percentage = finite(event.percentage);
    return write(sent);
}

std::expected<void, Error> applyChanges(std::string_view json, BeforeRequestEvent& event) {
    const auto members = membersOf(json);
    if (!members) return std::unexpected(members.error());
    auto url = optionalText(*members, "url");
    if (!url) return std::unexpected(url.error());
    if (!*url) return std::unexpected(Error{"url is not a string"});
    std::map<std::string, std::string> headers;
    if (const auto found = members->find("headers");
        found != members->end() && glz::read<kRead>(headers, found->second.str)) {
        return std::unexpected(Error{"headers is not an object with strings as values"});
    }
    auto user_agent = optionalText(*members, "userAgent");
    if (!user_agent) return std::unexpected(user_agent.error());

    event.url = std::move(**url);
    event.headers = std::move(headers);
    event.user_agent = std::move(*user_agent);
    return {};
}

std::expected<void, Error> applyChanges(std::string_view json, AuthRequiredEvent& event) {
    const auto members = membersOf(json);
    if (!members) return std::unexpected(members.error());
    auto username = optionalText(*members, "username");
    if (!username) return std::unexpected(username.error());
    auto password = optionalText(*members, "password");
    if (!password) return std::unexpected(password.error());

    event.username = std::move(*username);
    event.password = std::move(*password);
    return {};
}

std::expected<void, Error> applyChanges(std::string_view json, CompletedEvent& event) {
    const auto members = membersOf(json);
    if (!members) return std::unexpected(members.error());
    auto new_filename = optionalText(*members, "newFilename");
    if (!new_filename) return std::unexpected(new_filename.error());
    auto move_to_path = optionalText(*members, "moveToPath");
    if (!move_to_path) return std::unexpected(move_to_path.error());

    event.new_filename = std::move(*new_filename);
    event.move_to_path = std::move(*move_to_path);
    return {};
}

std::optional<double> percentageOf(uint64_t downloaded, std::optional<uint64_t> total) {
    if (!total || *total == 0) return std::nullopt;
    // A server can send more than the length that it gave.
    return std::min(static_cast<double>(downloaded) / static_cast<double>(*total) * 100.0, 100.0);
}

}  // namespace dwso
