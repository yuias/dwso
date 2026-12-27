#include "engine/part_plan.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <optional>
#include <string>

#include "engine/response.h"
#include "model/task.h"

namespace dwso {
namespace {

const std::string kStrong = "\"v1\"";
const std::string kWeak = "W/\"v1\"";
const std::string kDate = "Wed, 21 Oct 2015 07:28:00 GMT";
const std::string kLater = "Thu, 22 Oct 2015 07:28:00 GMT";

// A task that created its file, with what a GET stored.
DownloadTask task(std::optional<std::string> etag = kStrong, std::optional<std::string> last_modified = kDate,
                  std::optional<uint64_t> size = 100) {
    return {.filename = "file.bin",
            .size = size,
            .etag = std::move(etag),
            .last_modified = std::move(last_modified),
            .filename_settled = true};
}

ServerInfo head(std::optional<std::string> etag = kStrong, std::optional<std::string> last_modified = kDate,
                std::optional<uint64_t> size = 100) {
    return {.status = 200,
            .size = size,
            .resume_supported = true,
            .etag = std::move(etag),
            .last_modified = std::move(last_modified)};
}

void checkContinue(const PartPlan& plan, const std::optional<std::string>& if_range, uint64_t offset = 40) {
    CHECK(plan.action == PartAction::Continue);
    CHECK(plan.offset == offset);
    CHECK(plan.if_range == if_range);
    CHECK_FALSE(plan.changed);
}

void checkAction(const PartPlan& plan, PartAction action, bool changed = false) {
    CHECK(plan.action == action);
    CHECK(plan.offset == 0);
    CHECK_FALSE(plan.if_range);
    CHECK(plan.changed == changed);
}

PartPlan plan(const DownloadTask& of, const std::optional<ServerInfo>& answer, std::optional<uint64_t> file_size = 40) {
    return planPart(of, answer ? &*answer : nullptr, file_size);
}

TEST_CASE("A task without a file of its own gets a new one") {
    DownloadTask unsettled = task();
    unsettled.filename_settled = false;
    checkAction(plan(unsettled, head()), PartAction::New);
    checkAction(plan(unsettled, std::nullopt), PartAction::New);
    checkAction(plan(task(), head(), std::nullopt), PartAction::New);
    for (const std::string name : {"..\\escaped.bin", "../escaped.bin", "NUL", "a.", ""}) {
        DownloadTask edited = task();
        edited.filename = name;
        checkAction(plan(edited, head()), PartAction::New);
    }
}

// An unrelated file of the same name must be neither extended nor emptied.
TEST_CASE("A paused or failed task that never took its name does not take the file of that name") {
    for (const DownloadStatus status : {DownloadStatus::Paused, DownloadStatus::Error}) {
        DownloadTask never = task();
        never.status = status;
        never.downloaded = 40;
        never.filename_settled = false;
        checkAction(plan(never, head()), PartAction::New);
    }
}

TEST_CASE("An empty file is filled from the start") {
    checkAction(plan(task(), head(), 0), PartAction::Restart);
    checkAction(plan(task(), std::nullopt, 0), PartAction::Restart);
}

TEST_CASE("A server that says it takes no ranges gives the whole file again") {
    ServerInfo answer = head();
    answer.resume_supported = false;
    checkAction(plan(task(), answer), PartAction::Restart);
}

TEST_CASE("A resource that changed is downloaded again") {
    checkAction(plan(task(), head("\"v2\"")), PartAction::Restart, true);
    checkAction(plan(task(kWeak), head("W/\"v2\"")), PartAction::Restart, true);
    checkAction(plan(task(kStrong), head(kWeak)), PartAction::Restart, true);
    // Without an etag on both sides, the size and the date are compared.
    checkAction(plan(task(std::nullopt), head(std::nullopt, kDate, 101)), PartAction::Restart, true);
    checkAction(plan(task(std::nullopt), head(std::nullopt, kLater)), PartAction::Restart, true);
    checkAction(plan(task(), head(std::nullopt, kLater)), PartAction::Restart, true);
    checkAction(plan(task(std::nullopt), head("\"v2\"", kLater)), PartAction::Restart, true);
    checkAction(plan(task(std::nullopt, std::nullopt), head(std::nullopt, kDate, 101)), PartAction::Restart, true);
}

// The stored values describe the bytes in the file, so a change is seen also after a GET that failed.
TEST_CASE("The values of a HEAD are not taken for those of the file") {
    const DownloadTask stored = task();
    checkAction(plan(stored, head("\"v2\"", kLater, 200)), PartAction::Restart, true);
    checkAction(plan(stored, head("\"v2\"", kLater, 200)), PartAction::Restart, true);
    CHECK(stored.etag == kStrong);
    checkContinue(plan(stored, std::nullopt), kStrong);
}

TEST_CASE("A part of an unchanged resource is continued at the size of the file") {
    checkContinue(plan(task(), head()), kStrong);
    checkContinue(plan(task(), head(), 1000), kStrong, 1000);
    // The size and the date do not count when both sides have an etag.
    checkContinue(plan(task(), head(kStrong, kLater, 101)), kStrong);
    // A weak etag cannot be used for If-Range.
    checkContinue(plan(task(kWeak), head(kWeak)), kDate);
    checkContinue(plan(task(kWeak, std::nullopt), head(kWeak, std::nullopt)), std::nullopt);
    checkContinue(plan(task(std::nullopt), head(std::nullopt)), kDate);
    checkContinue(plan(task(std::nullopt, std::nullopt), head(std::nullopt, std::nullopt)), std::nullopt);
    // A value that the HEAD leaves out is no change.
    checkContinue(plan(task(), head(std::nullopt, std::nullopt, 100)), kStrong);
    checkContinue(plan(task(std::nullopt), head(std::nullopt, kDate, std::nullopt)), kDate);
    // The status of the task plays no part.
    for (const DownloadStatus status : {DownloadStatus::Pending, DownloadStatus::Paused, DownloadStatus::Error}) {
        DownloadTask other = task();
        other.status = status;
        checkContinue(plan(other, head()), kStrong);
    }
}

TEST_CASE("With nothing to compare, the part is continued on the condition that the server checks it") {
    const ServerInfo bare = head(std::nullopt, std::nullopt, std::nullopt);
    for (const std::optional<ServerInfo>& answer : {std::optional<ServerInfo>(), std::optional(bare)}) {
        checkContinue(plan(task(), answer), kStrong);
        checkContinue(plan(task(std::nullopt), answer), kDate);
        checkContinue(plan(task(kWeak), answer), kDate);
    }
}

TEST_CASE("With nothing to compare and nothing for the server to check, the file is downloaded again") {
    const ServerInfo bare = head(std::nullopt, std::nullopt, std::nullopt);
    for (const std::optional<ServerInfo>& answer : {std::optional<ServerInfo>(), std::optional(bare)}) {
        checkAction(plan(task(std::nullopt, std::nullopt), answer), PartAction::Restart);
        checkAction(plan(task(std::nullopt, std::nullopt, std::nullopt), answer), PartAction::Restart);
        checkAction(plan(task(kWeak, std::nullopt), answer), PartAction::Restart);
        checkAction(plan(task("", ""), answer), PartAction::Restart);
    }
}

// The size of an error page is not that of the file, and does not make the resource look changed.
TEST_CASE("A part is continued after a HEAD that was refused") { checkContinue(plan(task(), std::nullopt), kStrong); }

std::optional<ContentRange> range(uint64_t first, uint64_t last, std::optional<uint64_t> total) {
    return ContentRange{.first = first, .last = last, .total = total};
}

TEST_CASE("The body of an answer to a GET without Range rewrites the file") {
    for (const long status : {200, 201, 203, 204, 299})
        CHECK(bodyAction(status, std::nullopt, 0) == BodyAction::Rewrite);
    for (const long status : {100, 199, 206, 300, 302, 401, 404, 416, 500}) {
        CHECK(bodyAction(status, std::nullopt, 0) == BodyAction::Refuse);
    }
    CHECK(bodyAction(206, range(0, 99, 100), 0) == BodyAction::Refuse);
}

TEST_CASE("A part from the offset to the last byte is appended") {
    CHECK(bodyAction(206, range(40, 99, 100), 40) == BodyAction::Append);
    CHECK(bodyAction(206, range(40, 40, 41), 40) == BodyAction::Append);
    CHECK(bodyAction(206, range(40, 99, std::nullopt), 40) == BodyAction::Append);
}

TEST_CASE("The whole file as the answer to a Range rewrites the file") {
    CHECK(bodyAction(200, std::nullopt, 40) == BodyAction::Rewrite);
    CHECK(bodyAction(200, range(40, 99, 100), 40) == BodyAction::Rewrite);
}

TEST_CASE("416, and a part that does not continue the file, are refused") {
    CHECK(bodyAction(416, std::nullopt, 40) == BodyAction::Refuse);
    CHECK(bodyAction(206, std::nullopt, 40) == BodyAction::Refuse);
    CHECK(bodyAction(206, range(0, 99, 100), 40) == BodyAction::Refuse);
    CHECK(bodyAction(206, range(39, 99, 100), 40) == BodyAction::Refuse);
    CHECK(bodyAction(206, range(41, 99, 100), 40) == BodyAction::Refuse);
    CHECK(bodyAction(206, range(40, 98, 100), 40) == BodyAction::Refuse);
    CHECK(bodyAction(206, range(40, 100, 100), 40) == BodyAction::Refuse);
    CHECK(bodyAction(206, range(40, UINT64_MAX, 0), 40) == BodyAction::Refuse);
}

TEST_CASE("Any other answer to a Range is refused") {
    for (const long status : {199, 201, 203, 204, 301, 401, 404, 407, 500}) {
        CHECK(bodyAction(status, range(40, 99, 100), 40) == BodyAction::Refuse);
    }
}

}  // namespace
}  // namespace dwso
