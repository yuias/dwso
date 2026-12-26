#include "model/message_json.h"

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/time.h"
#include "base/uuid.h"
#include "model/messages.h"

namespace dwso {
namespace {

// The nil UUID, which Uuid{} is.
#define ID "00000000-0000-0000-0000-000000000000"

// A task with only the members that may not be missing, as it stands in a reply.
#define TASK                                                                                                           \
    R"({"id":")" ID R"(","url":"u","filename":"f","save_path":"s","folder_id":"d","downloaded":0,"status":"pending",)" \
    R"("priority":0,"created_at":"2026-01-02T03:04:05Z","headers":{},"resume_supported":false,"logs":[],)"             \
    R"("retry_count":0,"filename_settled":false})"

DownloadTask task() {
    return {.url = "u",
            .filename = "f",
            .save_path = "s",
            .folder_id = "d",
            .created_at = *parseTimestamp("2026-01-02T03:04:05Z")};
}

const std::vector<std::pair<Request, std::string_view>> kRequests{
        {request::Ping{}, R"({"type":"ping"})"},
        {request::Status{}, R"({"type":"status"})"},
        {request::Shutdown{}, R"({"type":"shutdown"})"},
        {request::Add{.url = "u", .headers = {{"X-Test", "1"}}},
         R"({"type":"add","url":"u","folder":null,"referrer":null,"headers":[{"name":"X-Test","value":"1"}],"immediate":false,"no_expand":false})"},
        {request::Add{.url = "u", .folder = "f", .referrer = "r", .immediate = true, .no_expand = true},
         R"({"type":"add","url":"u","folder":"f","referrer":"r","headers":[],"immediate":true,"no_expand":true})"},
        {request::List{.statuses = {DownloadStatus::Pending, DownloadStatus::Deleted}, .folder = "f"},
         R"({"type":"list","statuses":["pending","deleted"],"folder":"f"})"},
        {request::List{}, R"({"type":"list","statuses":[],"folder":null})"},
        {request::Get{}, R"({"type":"get","id":")" ID R"("})"},
        {request::Start{}, R"({"type":"start","id":")" ID R"("})"},
        {request::Pause{}, R"({"type":"pause","id":")" ID R"("})"},
        {request::Remove{}, R"({"type":"remove","id":")" ID R"("})"},
        {request::StartAll{}, R"({"type":"start_all","folder":null})"},
        {request::PauseAll{.folder = "f"}, R"({"type":"pause_all","folder":"f"})"},
        {request::Modify{.edit = {.referrer = "r",
                                  .clear_referrer = true,
                                  .set_headers = {{"a", "b"}},
                                  .remove_headers = {"c"}}},
         R"({"type":"modify","id":")" ID
         R"(","edit":{"referrer":"r","clear_referrer":true,"set_headers":[{"name":"a","value":"b"}],"remove_headers":["c"]}})"},
        {request::Wait{.timeout_secs = UINT64_MAX},
         R"({"type":"wait","id":")" ID R"(","timeout_secs":18446744073709551615})"},
        {request::Wait{}, R"({"type":"wait","id":")" ID R"(","timeout_secs":null})"},
        {request::ReloadScripts{}, R"({"type":"reload_scripts"})"},
        {request::SetScriptEnabled{.name = "a.js", .enabled = true},
         R"({"type":"set_script_enabled","name":"a.js","enabled":true})"},
        {request::Move{.op = move_op::ToTop{}}, R"({"type":"move","id":")" ID R"(","op":{"op":"to_top"}})"},
        {request::Move{.op = move_op::ToBottom{}}, R"({"type":"move","id":")" ID R"(","op":{"op":"to_bottom"}})"},
        {request::Move{.op = move_op::Before{}},
         R"({"type":"move","id":")" ID R"(","op":{"op":"before","id":")" ID R"("}})"},
        {request::Move{.op = move_op::Folder{.folder = "f"}},
         R"({"type":"move","id":")" ID R"(","op":{"op":"folder","folder":"f"}})"},
        {request::Priority{.priority = -5}, R"({"type":"priority","id":")" ID R"(","priority":-5})"},
        {request::ConfigGet{.key = "k"}, R"({"type":"config_get","key":"k"})"},
        {request::ConfigSet{.key = "k", .value = "v"}, R"({"type":"config_set","key":"k","value":"v"})"},
};

const std::vector<std::pair<Response, std::string_view>> kResponses{
        {response::Pong{.pid = 7, .version = "v"}, R"({"type":"pong","protocol":1,"pid":7,"version":"v"})"},
        {response::Status{.status = {.pid = 1,
                                     .version = "v",
                                     .uptime_secs = 2,
                                     .pipe_name = R"(\\.\pipe\x)",
                                     .config_dir = "d",
                                     .scripts_active = true,
                                     .pending = 3,
                                     .downloading = 4,
                                     .paused = 5,
                                     .error = 6,
                                     .history = 7}},
         R"({"type":"status","status":{"pid":1,"version":"v","protocol":1,"uptime_secs":2,"pipe_name":"\\\\.\\pipe\\x","config_dir":"d","scripts_active":true,"pending":3,"downloading":4,"paused":5,"error":6,"history":7}})"},
        {response::Ok{.message = "m"}, R"({"type":"ok","message":"m"})"},
        {response::Added{.added = {{.url = "u", .folder_id = "f", .started = true}},
                         .skipped = {{.url = "v", .reason = "duplicate"}}},
         R"({"type":"added","added":[{"id":")" ID
         R"(","url":"u","folder_id":"f","started":true,"start_error":null}],"skipped":[{"url":"v","reason":"duplicate"}]})"},
        {response::Added{}, R"({"type":"added","added":[],"skipped":[]})"},
        {response::Tasks{.tasks = {task(), task()}}, R"({"type":"tasks","tasks":[)" TASK "," TASK "]}"},
        {response::Tasks{}, R"({"type":"tasks","tasks":[]})"},
        {response::Task{.task = task(), .in_history = true}, R"({"type":"task","task":)" TASK R"(,"in_history":true})"},
        {response::Waited{.outcome = WaitOutcome::Completed, .task = task()},
         R"({"type":"waited","outcome":"completed","task":)" TASK "}"},
        {response::Waited{.outcome = WaitOutcome::Timeout}, R"({"type":"waited","outcome":"timeout","task":null})"},
        {response::Waited{.outcome = WaitOutcome::Failed}, R"({"type":"waited","outcome":"failed","task":null})"},
        {response::Waited{.outcome = WaitOutcome::Paused}, R"({"type":"waited","outcome":"paused","task":null})"},
        {response::Waited{.outcome = WaitOutcome::Removed}, R"({"type":"waited","outcome":"removed","task":null})"},
        {response::Value{.value = "v"}, R"({"type":"value","value":"v"})"},
        {response::Error{.code = ErrorCode::NotFound, .message = "m"},
         R"({"type":"error","code":"not_found","message":"m"})"},
        {response::Error{.code = ErrorCode::InvalidInput, .message = "m"},
         R"({"type":"error","code":"invalid_input","message":"m"})"},
        {response::Error{.code = ErrorCode::Unsupported, .message = "m"},
         R"({"type":"error","code":"unsupported","message":"m"})"},
        {response::Error{.code = ErrorCode::Internal, .message = "m"},
         R"({"type":"error","code":"internal","message":"m"})"},
};

Request request(std::string_view line) {
    const auto decoded = decodeRequest(line);
    INFO(line);
    INFO((decoded ? "" : decoded.error().message));
    REQUIRE(decoded);
    return *decoded;
}

Response response(std::string_view line) {
    const auto decoded = decodeResponse(line);
    INFO(line);
    INFO((decoded ? "" : decoded.error().message));
    REQUIRE(decoded);
    return *decoded;
}

TEST_CASE("Every request has its wire text and is read back") {
    std::set<size_t> types;
    for (const auto& [message, text] : kRequests) {
        CHECK(encodeRequest(message) == text);
        CHECK(request(text) == message);
        types.insert(message.index());
    }
    CHECK(types.size() == std::variant_size_v<Request>);
}

TEST_CASE("Every response has its wire text and is read back") {
    std::set<size_t> types;
    for (const auto& [message, text] : kResponses) {
        CHECK(encodeResponse(message) == text);
        CHECK(response(text) == message);
        types.insert(message.index());
    }
    CHECK(types.size() == std::variant_size_v<Response>);
}

TEST_CASE("Absent members of a message take their defaults") {
    CHECK(request(R"({"type":"add","url":"https://example.com/file"})") ==
          Request(request::Add{.url = "https://example.com/file"}));
    CHECK(request(R"({"type":"list"})") == Request(request::List{}));
    CHECK(request(R"({"type":"modify","id":")" ID R"(","edit":{}})") == Request(request::Modify{}));
    CHECK(request(R"({"type":"wait","id":")" ID R"("})") == Request(request::Wait{}));
    CHECK(request(R"({"type":"start_all"})") == Request(request::StartAll{}));
    CHECK(request(R"({"type":"pause_all"})") == Request(request::PauseAll{}));
    CHECK(response(R"({"type":"added"})") == Response(response::Added{}));
    CHECK(response(R"({"type":"tasks"})") == Response(response::Tasks{}));
    CHECK(response(R"({"type":"waited","outcome":"timeout"})") ==
          Response(response::Waited{.outcome = WaitOutcome::Timeout}));
    CHECK(response(R"({"type":"added","added":[{"id":")" ID R"(","url":"u","folder_id":"f","started":false}]})") ==
          Response(response::Added{.added = {{.url = "u", .folder_id = "f"}}}));
    CHECK(request(R"({"type":"ping","extra":[1,2]})") == Request(request::Ping{}));
    CHECK(request(R"({"type":"get","extra":{"type":"ping"},"id":")" ID R"("})") == Request(request::Get{}));
}

TEST_CASE("The type may be the last member") {
    CHECK(request(R"({"url":"u","type":"add"})") == Request(request::Add{.url = "u"}));
    CHECK(request(R"({"op":{"folder":"f","op":"folder"},"id":")" ID R"(","type":"move"})") ==
          Request(request::Move{.op = move_op::Folder{.folder = "f"}}));
    CHECK(response(R"({"message":"m","type":"ok"})") == Response(response::Ok{.message = "m"}));
}

TEST_CASE("Bad input is refused") {
    for (const std::string_view line : {R"({"type":"bogus"})",
                                        "{}",
                                        "not json",
                                        "",
                                        R"("ping")",
                                        R"(["ping"])",
                                        R"({"type":1})",
                                        R"({"type":"move","id":")" ID R"(","op":{"op":"sideways"}})",
                                        R"({"type":"move","id":")" ID R"(","op":{}})",
                                        R"({"type":"move","id":")" ID R"(","op":null})",
                                        R"({"type":"move","id":")" ID R"(","op":"to_top"})",
                                        R"({"type":"move","id":")" ID R"("})",
                                        R"({"type":"move","id":")" ID R"(","op":{"op":"before"}})",
                                        R"({"type":"get","id":"not-a-uuid"})",
                                        R"({"type":"get"})",
                                        R"({"type":"add"})",
                                        R"({"type":"add","url":null})",
                                        R"({"type":"add","url":"u","headers":null})",
                                        R"({"type":"add","url":"u","immediate":null})",
                                        R"({"type":"add","url":"u","headers":[{"name":"a"}]})",
                                        R"({"type":"list","statuses":null})",
                                        R"({"type":"list","statuses":["waiting"]})",
                                        R"({"type":"modify","id":")" ID R"("})",
                                        R"({"type":"modify","id":")" ID R"(","edit":{"set_headers":null}})",
                                        R"({"type":"priority","id":")" ID R"(","priority":2147483648})",
                                        R"({"type":"wait","id":")" ID R"(","timeout_secs":-1})",
                                        R"({"type":"config_set","key":"k"})",
                                        R"({"type":"ping"}{})",
                                        R"({"type":"ping"} x)",
                                        R"({"type":"get","id":")" ID R"("} {})",
                                        R"({"type":"ping","extra":[1,]})"}) {
        INFO(line);
        CHECK_FALSE(decodeRequest(line));
    }
    for (const std::string_view line :
         {R"({"type":"bogus"})", "{}", "not json", R"({"type":"ok"})", R"({"type":"added","added":null})",
          R"({"type":"tasks","tasks":null})", R"({"type":"task","in_history":false})",
          R"({"type":"error","code":"teapot","message":"m"})", R"({"type":"pong","protocol":1,"pid":1})",
          R"({"type":"ok","message":"m"},)"}) {
        INFO(line);
        CHECK_FALSE(decodeResponse(line));
    }
}

TEST_CASE("An error says which message it was and what is wrong") {
    CHECK(decodeRequest(R"({"type":"bogus"})").error().message == "parse request: unknown variant `bogus`");
    CHECK(decodeResponse("{}").error().message.starts_with("parse response: missing_key type"));
    CHECK(decodeRequest(R"({"type":"get"})").error().message.starts_with("parse request: missing_key id"));
}

TEST_CASE("White space around a line and ill-formed UTF-8 in it are accepted") {
    // White space around the message, also outside what JSON takes for white space.
    CHECK(request("\xC2\xA0\f {\"type\":\"ping\"}\r\n\v") == Request(request::Ping{}));
    // Ill-formed UTF-8 is replaced, one character for each ill-formed part.
    CHECK(request("{\"type\":\"config_get\",\"key\":\"a\xFF\xE3\x81z\"}") ==
          Request(request::ConfigGet{.key = "a\xEF\xBF\xBD\xEF\xBF\xBDz"}));
}

TEST_CASE("A message with any text is one line") {
    std::string text;
    for (char c = 0; c < 0x20; ++c) text += c;
    text += "\"\\ 日本 \xE2\x80\xA8";
    DownloadTask with_text = task();
    with_text.filename = text;
    const Response message = response::Task{.task = with_text};
    const std::string line = encodeResponse(message);
    CHECK_FALSE(line.contains('\n'));
    CHECK(response(line) == message);
}

}  // namespace
}  // namespace dwso
