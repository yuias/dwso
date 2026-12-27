#include "engine/queue.h"

#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/uuid.h"
#include "model/task.h"

namespace dwso {
namespace {

DownloadTask task(std::string folder = "f", std::string url = "https://example.com/file.txt",
                  DownloadStatus status = DownloadStatus::Pending) {
    return {.id = Uuid::random(), .url = std::move(url), .folder_id = std::move(folder), .status = status};
}

std::vector<Uuid> idsOf(const std::vector<DownloadTask>& tasks) {
    std::vector<Uuid> ids;
    for (const DownloadTask& each : tasks) ids.push_back(each.id);
    return ids;
}

// Three records in one folder.
struct Three {
    Three() {
        for (const DownloadTask& each : {a, b, c}) queue.add(each);
    }

    std::vector<Uuid> order() const { return queue.order("f"); }

    DownloadTask a = task();
    DownloadTask b = task();
    DownloadTask c = task();
    Queue queue;
};

TEST_CASE("A record is added, found, changed in place and taken") {
    Queue queue;
    CHECK(queue.all().empty());
    CHECK(queue.order("f").empty());
    const DownloadTask one = task();

    queue.add(one);

    REQUIRE(queue.find(one.id) != nullptr);
    CHECK(*queue.find(one.id) == one);
    queue.find(one.id)->priority = 3;
    const Queue& same = queue;
    REQUIRE(same.find(one.id) != nullptr);
    CHECK(same.find(one.id)->priority == 3);
    CHECK(queue.find(Uuid::random()) == nullptr);
    CHECK(same.find(Uuid::random()) == nullptr);

    const std::optional<DownloadTask> taken = queue.take(one.id);
    REQUIRE(taken.has_value());
    CHECK(taken->id == one.id);
    CHECK(taken->priority == 3);
    CHECK(queue.find(one.id) == nullptr);
    CHECK_FALSE(queue.take(one.id));
    CHECK(queue.all().empty());
}

TEST_CASE("All records come folder by folder by key, in the order of their queues") {
    const DownloadTask second = task("b");
    const DownloadTask first = task("a");
    const DownloadTask third = task("b");
    const DownloadTask last = task("c", "u", DownloadStatus::Completed);

    const Queue queue({second, first, last, third});

    CHECK(idsOf(queue.all()) == std::vector<Uuid>{first.id, second.id, third.id, last.id});
    CHECK(queue.order("b") == std::vector<Uuid>{second.id, third.id});
}

TEST_CASE("A record moves to the top and to the bottom of its folder") {
    Three three;

    CHECK(three.queue.moveToTop(three.c.id));
    CHECK(three.order() == std::vector<Uuid>{three.c.id, three.a.id, three.b.id});
    CHECK(three.queue.moveToTop(three.c.id));
    CHECK(three.order() == std::vector<Uuid>{three.c.id, three.a.id, three.b.id});

    CHECK(three.queue.moveToBottom(three.c.id));
    CHECK(three.order() == std::vector<Uuid>{three.a.id, three.b.id, three.c.id});
    CHECK(three.queue.moveToBottom(three.c.id));
    CHECK(three.order() == std::vector<Uuid>{three.a.id, three.b.id, three.c.id});

    CHECK_FALSE(three.queue.moveToTop(Uuid::random()));
    CHECK_FALSE(three.queue.moveToBottom(Uuid::random()));
}

TEST_CASE("A record moves before another of its folder, from either side") {
    Three three;

    CHECK(three.queue.moveBefore(three.c.id, three.a.id));
    CHECK(three.order() == std::vector<Uuid>{three.c.id, three.a.id, three.b.id});
    CHECK(three.queue.moveBefore(three.c.id, three.b.id));
    CHECK(three.order() == std::vector<Uuid>{three.a.id, three.c.id, three.b.id});
    CHECK(three.queue.moveBefore(three.a.id, three.c.id));
    CHECK(three.order() == std::vector<Uuid>{three.a.id, three.c.id, three.b.id});
}

TEST_CASE("A record does not move before itself, a record of another folder or one that is not there") {
    Three three;
    const DownloadTask other = task("g");
    three.queue.add(other);
    const std::vector<Uuid> before = three.order();

    CHECK_FALSE(three.queue.moveBefore(three.b.id, three.b.id));
    CHECK_FALSE(three.queue.moveBefore(three.b.id, other.id));
    CHECK_FALSE(three.queue.moveBefore(other.id, three.b.id));
    CHECK_FALSE(three.queue.moveBefore(three.b.id, Uuid::random()));
    CHECK_FALSE(three.queue.moveBefore(Uuid::random(), three.b.id));

    CHECK(three.order() == before);
    CHECK(three.queue.order("g") == std::vector<Uuid>{other.id});
}

TEST_CASE("A URL is found by its text, in its own folder only") {
    Queue queue;
    const DownloadTask one = task("f", "https://example.com/file.txt", DownloadStatus::Completed);
    CHECK_FALSE(queue.containsUrl("f", one.url));

    queue.add(one);

    CHECK(queue.containsUrl("f", one.url));
    CHECK_FALSE(queue.containsUrl("g", one.url));
    CHECK_FALSE(queue.containsUrl("f", "https://example.com/other.txt"));
    CHECK_FALSE(queue.containsUrl("f", "https://EXAMPLE.com/file.txt"));
}

TEST_CASE("History holds one record for each id") {
    History history;
    CHECK(history.all().empty());
    const DownloadTask one = task();

    CHECK(history.add(one));
    CHECK_FALSE(history.add(one));

    CHECK(history.all().size() == 1);
    REQUIRE(history.find(one.id) != nullptr);
    CHECK(history.find(one.id)->id == one.id);
}

TEST_CASE("A record is taken from History, and History is cleared") {
    History history;
    const DownloadTask one = task();
    history.add(one);
    history.add(task("f", "u", DownloadStatus::Error));

    const std::optional<DownloadTask> taken = history.take(one.id);

    REQUIRE(taken.has_value());
    CHECK(taken->id == one.id);
    CHECK_FALSE(history.take(one.id));
    CHECK(history.find(one.id) == nullptr);
    CHECK(history.all().size() == 1);
    history.clear();
    CHECK(history.all().empty());
}

TEST_CASE("History drops the oldest records over its capacity") {
    History history;
    const DownloadTask first = task();
    const DownloadTask second = task();
    history.add(first);
    history.add(second);

    for (size_t i = 0; i < History::kCapacity - 1; ++i) history.add(task());

    CHECK(history.all().size() == History::kCapacity);
    CHECK(history.find(first.id) == nullptr);
    CHECK(history.all().front().id == second.id);
}

TEST_CASE("The count of completed downloads stays when records are dropped") {
    History history;
    const DownloadTask one = task("f", "u", DownloadStatus::Completed);
    history.addCompleted(one);
    history.addCompleted(one);
    history.add(task("f", "u", DownloadStatus::Deleted));
    CHECK(history.completedCount() == 1);

    for (size_t i = 0; i < History::kCapacity; ++i) history.addCompleted(task());

    CHECK(history.all().size() == History::kCapacity);
    CHECK(history.completedCount() == History::kCapacity + 1);
}

}  // namespace
}  // namespace dwso
