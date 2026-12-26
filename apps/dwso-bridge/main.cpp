// The native messaging host of the browser extension: it hands URLs to a running dwso. Requests come on standard input
// and answers go to standard output as frames, each a length of 4 bytes, little endian, and that many bytes of JSON.
// Nothing else may be written to standard output; diagnostics go to standard error. The command line, on which the
// browser passes arguments of its own, is not looked at.

#include <windows.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

#include <glaze/glaze.hpp>

#include "base/error.h"
#include "base/paths.h"
#include "base/utf.h"
#include "model/message_json.h"
#include "model/messages.h"
#include "model/pipe_name.h"
#include "platform/windows/folders.h"
#include "platform/windows/pipe_client.h"

// Not an unnamed namespace: glaze finds the names of the members through a type with linkage.
namespace bridge_wire {

struct Request {
    std::string type{};
    std::optional<std::string> url = std::nullopt;
    std::optional<std::string> pipe = std::nullopt;
};

}  // namespace bridge_wire

namespace dwso {
namespace {

// The browser takes 1 MiB from a host. Requests to the host may be larger.
constexpr uint32_t kMaxRequestBytes = 4 * 1024 * 1024;
constexpr std::chrono::seconds kSendTimeout(30);

struct Answer {
    std::string_view type;
    std::string message{};  // left out when empty
};

Answer errorAnswer(std::string message) { return {.type = "error", .message = std::move(message)}; }

void diagnose(std::string_view text) {
    const std::string line = std::format("dwso-bridge: {}\n", text);
    DWORD written = 0;
    // There is nowhere to report that standard error cannot be written.
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

struct JsonOptions : glz::opts {
    bool validate_skipped = true;  // the value of an unknown key must be valid JSON
    bool validate_trailing_whitespace = true;
};

constexpr JsonOptions kReadOptions = [] {
    JsonOptions options{};
    options.null_terminated = false;  // the text is a view
    options.error_on_unknown_keys = false;
    return options;
}();

std::expected<bridge_wire::Request, std::string> parseRequest(std::string_view text) {
    // Checked here, because glaze does not look into all of the text.
    if (!isUtf8(text)) return std::unexpected("the text is not UTF-8");
    bridge_wire::Request request;
    glz::error_ctx error = glz::read<kReadOptions>(request, text);
    if (!error) {
        // That read does not check the keys that it does not know, so the text is read once more as a whole.
        glz::skip all{};
        error = glz::read<kReadOptions>(all, text);
        if (!error) return request;
    }
    return std::unexpected(std::format("{} at byte {}", glz::format_error(error.ec), error.count));
}

// `url` is that of an `add_url` request. An `added` reply answers only such a request, with the URL as it was sent and
// not as dwso has expanded it.
Answer translate(const Response& reply, const std::optional<std::string>& url) {
    if (std::holds_alternative<response::Pong>(reply)) return {.type = "pong"};
    if (const auto* ok = std::get_if<response::Ok>(&reply)) return {.type = "ok", .message = ok->message};
    if (const auto* error = std::get_if<response::Error>(&reply)) return errorAnswer(error->message);
    if (const auto* added = std::get_if<response::Added>(&reply); added != nullptr && url) {
        if (!added->added.empty()) return {.type = "ok", .message = "URL queued: " + *url};
        if (!added->skipped.empty()) return errorAnswer("URL not queued: " + added->skipped.front().reason);
        return errorAnswer("URL not queued");
    }
    return errorAnswer(std::format("unexpected reply from dwso: {}", responseType(reply)));
}

// `default_pipe` is the pipe of the config directory, or why it is not known.
Answer answerTo(std::string_view payload, const std::expected<std::string, std::string>& default_pipe,
                bool allow_override) {
    const auto request = parseRequest(payload);
    if (!request) return errorAnswer("invalid request: " + request.error());

    Request forwarded = request::Ping{};
    std::optional<std::string> url;
    if (request->type == "add_url") {
        if (!request->url) return errorAnswer("invalid request: missing field `url`");
        url = request->url;
        forwarded = request::Add{.url = *url};
    } else if (request->type != "ping") {
        return errorAnswer(std::format("invalid request: unknown variant `{}`", request->type));
    }

    // The JSON comes from the extension, which must not choose among the pipes of this machine unless the user allows
    // it.
    std::string pipe;
    if (request->pipe && allow_override) {
        const auto valid = validatePipeName(*request->pipe);
        if (!valid) return errorAnswer("invalid pipe override: " + valid.error().message);
        pipe = *request->pipe;
    } else {
        if (request->pipe) {
            diagnose("ignoring 'pipe' override (allowed only with DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE set)");
        }
        if (!default_pipe) return errorAnswer(default_pipe.error());
        pipe = *default_pipe;
    }

    const auto reply = sendRequest(pipe, forwarded, kSendTimeout);
    if (!reply) {
        return errorAnswer(reply.error().kind == PipeErrorKind::NotFound ? "dwso is not running"
                                                                         : reply.error().message);
    }
    return translate(*reply, url);
}

std::expected<std::string, std::string> findDefaultPipe() {
    const auto dir = resolveConfigDir(processConfigDirLookup());
    if (!dir) return std::unexpected(dir.error().message);
    std::optional<std::string> override_name;
    if (const auto value = environmentVariable(L"DWSO_PIPE")) {
        // A value that is not Unicode counts as none.
        const std::u16string wide(value->begin(), value->end());
        std::string text = toUtf8(wide);
        if (toUtf16(text) == wide) override_name = std::move(text);
    }
    auto name = pipeName(*dir, override_name);
    if (!name) return std::unexpected(name.error().message);
    return std::move(*name);
}

// The answer as one JSON object, `type` first.
std::string answerJson(const Answer& answer) {
    std::string json = std::format(R"({{"type":"{}")", answer.type);
    if (!answer.message.empty()) {
        json += R"(,"message":")";
        for (const char c : answer.message) {
            switch (c) {
                case '"': json += R"(\")"; break;
                case '\\': json += R"(\\)"; break;
                case '\b': json += R"(\b)"; break;
                case '\t': json += R"(\t)"; break;
                case '\n': json += R"(\n)"; break;
                case '\f': json += R"(\f)"; break;
                case '\r': json += R"(\r)"; break;
                default:
                    if (static_cast<unsigned char>(c) < 0x20) {
                        std::format_to(std::back_inserter(json), R"(\u{:04x})", static_cast<unsigned char>(c));
                    } else {
                        json += c;
                    }
            }
        }
        json += '"';
    }
    json += '}';
    return json;
}

// Reads until `buffer` is full or the input ends, and returns the number of bytes read.
std::expected<size_t, std::string> readInput(HANDLE input, std::span<char> buffer) {
    size_t done = 0;
    while (done < buffer.size()) {
        DWORD count = 0;
        if (!ReadFile(input, buffer.data() + done, static_cast<DWORD>(buffer.size() - done), &count, nullptr)) {
            const DWORD error = GetLastError();
            if (error == ERROR_BROKEN_PIPE) break;  // the writer has closed
            return std::unexpected(errorText(std::error_code(static_cast<int>(error), std::system_category())));
        }
        if (count == 0) break;
        done += count;
    }
    return done;
}

// The payload of the next frame. Empty when the input ends before the first byte of a frame.
std::expected<std::optional<std::string>, std::string> readFrame(HANDLE input) {
    constexpr std::string_view kCutOff = "failed to fill whole buffer";
    std::array<char, 4> head{};
    const auto head_size = readInput(input, head);
    if (!head_size) return std::unexpected(head_size.error());
    if (*head_size == 0) return std::nullopt;
    if (*head_size < head.size()) return std::unexpected(std::string(kCutOff));

    uint32_t length = 0;
    for (size_t i = head.size(); i > 0; --i) length = length << 8 | static_cast<unsigned char>(head[i - 1]);
    if (length > kMaxRequestBytes) return std::unexpected(std::format("inbound message too large: {} bytes", length));

    std::string payload(length, '\0');
    const auto size = readInput(input, payload);
    if (!size) return std::unexpected(size.error());
    if (*size < length) return std::unexpected(std::string(kCutOff));
    return payload;
}

// Writes the frame in one write, so that the length is not sent without its payload.
bool writeFrame(HANDLE output, std::string_view payload) {
    std::string frame;
    for (int shift = 0; shift < 32; shift += 8) frame += static_cast<char>(payload.size() >> shift & 0xFF);
    frame += payload;
    for (std::string_view rest = frame; !rest.empty();) {
        DWORD written = 0;
        if (!WriteFile(output, rest.data(), static_cast<DWORD>(rest.size()), &written, nullptr)) return false;
        rest.remove_prefix(written);
    }
    return true;
}

int run() {
    // Once. A failure is reported with each request.
    const auto default_pipe = findDefaultPipe();
    const bool allow_override = environmentVariable(L"DWSO_BRIDGE_ALLOW_PIPE_OVERRIDE").has_value();
    const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);

    while (true) {
        const auto frame = readFrame(input);
        if (!frame) {
            writeFrame(output, answerJson(errorAnswer("bridge: read error: " + frame.error())));
            diagnose(frame.error());
            return 1;  // where the next frame begins is not known
        }
        if (!*frame) return 0;

        std::string answer;
        try {
            answer = answerJson(answerTo(**frame, default_pipe, allow_override));
        } catch (const std::exception& exception) {
            // The request still gets an answer. The text of the exception need not be UTF-8, so it is not sent.
            diagnose(exception.what());
            answer = answerJson(errorAnswer("bridge: internal error"));
        }
        if (!writeFrame(output, answer)) {
            diagnose("cannot write the answer");
            return 1;
        }
    }
}

}  // namespace
}  // namespace dwso

int main() {
    try {
        return dwso::run();
    } catch (const std::exception& exception) {
        // Outside the handling of one request there is no way to tell which request is open, so one answer is tried.
        dwso::diagnose(exception.what());
        dwso::writeFrame(GetStdHandle(STD_OUTPUT_HANDLE),
                         dwso::answerJson(dwso::errorAnswer("bridge: internal error")));
        return 1;
    }
}
