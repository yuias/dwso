#include "engine/slots.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "base/time.h"
#include "base/uuid.h"
#include "model/config.h"

namespace dwso {
namespace {

using Ids = std::vector<Uuid>;
using Running = std::vector<bool>;

Timestamp at(int seconds) { return Timestamp(std::chrono::seconds(seconds)); }

// A line with a clock and the queues of the folders: every download is created a second after the one before, and the
// queue of its folder is passed along.
struct Line {
    explicit Line(Limits limits) : slots(std::move(limits)) {}

    Uuid add(const std::string& folder, size_t place = SIZE_MAX) {
        const Uuid id = Uuid::random();
        Ids& queue = queues[folder];
        queue.insert(queue.begin() + static_cast<std::ptrdiff_t>(std::min(place, queue.size())), id);
        granted = slots.enter(id, folder, at(++seconds), queue);
        return id;
    }

    Running running(const Ids& ids) const {
        Running result;
        for (const Uuid& id : ids) result.push_back(!slots.waits(id));
        return result;
    }

    Slots slots;
    std::map<std::string, Ids> queues;
    Ids granted;  // by the last add
    int seconds = 0;
};

Limits limits(uint32_t total, uint32_t per_folder, std::optional<uint32_t> max_folders = std::nullopt) {
    return {.total = total, .per_folder = per_folder, .max_folders = max_folders};
}

TEST_CASE("A full folder does not hold back the others") {
    Limits of = limits(3, 3);
    of.folders = {{"a", 1}, {"b", 2}};
    Line line(of);
    const Uuid a1 = line.add("a");
    CHECK(line.granted == Ids{a1});
    const Uuid a2 = line.add("a");
    CHECK(line.granted.empty());
    const Uuid b1 = line.add("b");
    const Uuid a3 = line.add("a");
    const Uuid b2 = line.add("b");
    const Uuid b3 = line.add("b");
    CHECK(line.running({a1, a2, b1, a3, b2, b3}) == Running{true, false, true, false, true, false});

    CHECK(line.slots.leave(a1) == Ids{a2});
    CHECK(line.running({a2, a3, b3}) == Running{true, false, false});
    // A is full again, so B takes the free slot although A3 is earlier.
    CHECK(line.slots.leave(b1) == Ids{b3});
    CHECK(line.running({a2, a3, b3}) == Running{true, false, true});
}

TEST_CASE("The limit of the folders that run makes other folders wait") {
    Line line(limits(4, 2, 1));
    const Uuid a1 = line.add("a");
    const Uuid b1 = line.add("b");
    const Uuid a2 = line.add("a");
    // B waits for A to end although a slot is free, and A2 goes ahead of it.
    CHECK(line.running({a1, b1, a2}) == Running{true, false, true});
    CHECK(line.slots.leave(a1).empty());
    CHECK(line.running({b1, a2}) == Running{false, true});
    CHECK(line.slots.leave(a2) == Ids{b1});
}

TEST_CASE("A new order of a folder changes who goes first in the places of the folder") {
    Line line(limits(1, 1));
    const Uuid running = line.add("a");
    const Uuid b1 = line.add("b");
    const Uuid a = line.add("a");
    const Uuid b2 = line.add("b");

    line.slots.reorder("b", Ids{b2, b1});
    CHECK(line.slots.leave(running) == Ids{b2});
    CHECK(line.running({b2, a, b1}) == Running{true, false, false});
    CHECK(line.slots.leave(b2) == Ids{a});
}

TEST_CASE("A download that the order does not name goes last") {
    Line line(limits(1, 1));
    const Uuid running = line.add("a");
    const Uuid first = line.add("b");
    const Uuid second = line.add("b");

    line.slots.reorder("b", Ids{second});

    CHECK(line.slots.leave(running) == Ids{second});
    CHECK(line.slots.leave(second) == Ids{first});
}

TEST_CASE("A download that enters takes its place by the order of the queue of its folder") {
    Line line(limits(1, 1));
    const Uuid busy = line.add("a");
    const Uuid first = line.add("b");
    // It stands before the first one in the queue of the folder.
    const Uuid second = line.add("b", 0);

    CHECK(line.slots.leave(busy) == Ids{second});
    CHECK(line.running({first, second}) == Running{false, true});
}

TEST_CASE("The line is in the order of creation, and of entry for the same time") {
    Slots slots(limits(1, 5));
    const Uuid busy = Uuid::random();
    const Uuid late = Uuid::random();
    const Uuid early = Uuid::random();
    const Uuid same = Uuid::random();
    CHECK(slots.enter(busy, "a", at(1), Ids{busy}) == Ids{busy});
    CHECK(slots.enter(late, "b", at(9), Ids{late}).empty());
    CHECK(slots.enter(early, "c", at(2), Ids{early}).empty());
    CHECK(slots.enter(same, "d", at(2), Ids{same}).empty());

    CHECK(slots.leave(busy) == Ids{early});
    CHECK(slots.leave(early) == Ids{same});
    CHECK(slots.leave(same) == Ids{late});
}

TEST_CASE("A changed limit applies at once, and a lowered one stops nothing") {
    Line line(limits(3, 3));
    const Uuid a1 = line.add("a");
    const Uuid a2 = line.add("a");
    const Uuid a3 = line.add("a");
    const Uuid a4 = line.add("a");
    CHECK(line.running({a1, a2, a3, a4}) == Running{true, true, true, false});

    CHECK(line.slots.setLimits(limits(1, 1)).empty());
    CHECK(line.running({a1, a2, a3, a4}) == Running{true, true, true, false});
    CHECK(line.slots.leave(a1).empty());
    CHECK(line.slots.leave(a2).empty());
    CHECK(line.running({a3, a4}) == Running{true, false});
    CHECK(line.slots.leave(a3) == Ids{a4});

    const Uuid a5 = line.add("a");
    const Uuid a6 = line.add("a");
    CHECK(line.running({a5, a6}) == Running{false, false});
    CHECK(line.slots.setLimits(limits(3, 3)) == Ids{a5, a6});
}

TEST_CASE("A raised limit gives slots in the order of the line") {
    Line line(limits(1, 5));
    line.add("b");
    const Uuid b = line.add("b");
    const Uuid a = line.add("a");
    const Uuid c = line.add("c");

    CHECK(line.slots.setLimits(limits(4, 5)) == Ids{b, a, c});
    CHECK(line.slots.limits().total == 4);
}

TEST_CASE("A limit of 0 counts as 1") {
    Limits zero = limits(0, 0, 0);
    zero.folders = {{"a", 0}};
    Line line(zero);
    CHECK(line.slots.limits().total == 1);
    CHECK(line.slots.limits().per_folder == 1);
    CHECK(line.slots.limits().folders.at("a") == 1);
    CHECK(line.slots.limits().max_folders == 1);
    const Uuid a1 = line.add("a");
    const Uuid a2 = line.add("a");
    CHECK(line.running({a1, a2}) == Running{true, false});
    CHECK(line.slots.leave(a1) == Ids{a2});

    CHECK(line.slots.setLimits(zero).empty());
    const Uuid a3 = line.add("a");
    const Uuid a4 = line.add("a");
    CHECK(line.slots.leave(a2) == Ids{a3});
    CHECK(line.running({a3, a4}) == Running{true, false});
}

TEST_CASE("A download that leaves the line while it waits takes no slot") {
    Line line(limits(1, 1));
    const Uuid first = line.add("a");
    const Uuid second = line.add("a");
    const Uuid third = line.add("a");

    CHECK(line.slots.leave(second).empty());
    CHECK_FALSE(line.slots.waits(second));
    CHECK(line.slots.leave(first) == Ids{third});
    // Leaving again, or without having entered, changes nothing.
    CHECK(line.slots.leave(first).empty());
    CHECK(line.slots.leave(Uuid::random()).empty());
    CHECK(line.slots.leave(third).empty());
    const Uuid fourth = line.add("a");
    CHECK(line.granted == Ids{fourth});
}

TEST_CASE("A batch is ordered by creation across folders and by the queue within one") {
    const Uuid a1 = Uuid::random();
    const Uuid a2 = Uuid::random();
    const Uuid b1 = Uuid::random();
    const Uuid b2 = Uuid::random();
    // The queue of folder a holds a2 before a1, although a1 was created first.
    const std::vector<LineEntry> tasks{{"a", a2, at(3)}, {"a", a1, at(1)}, {"b", b1, at(2)}, {"b", b2, at(4)}};

    CHECK(lineOrder(tasks) == Ids{a2, b1, a1, b2});
    CHECK(lineOrder({}).empty());
}

TEST_CASE("The limits are those of the configuration") {
    Config config = defaultConfig("/data");
    config.folders.clear();
    config.download.max_concurrent = 7;
    Limits of = limitsOf(config);
    CHECK(of.total == 7);
    CHECK(of.per_folder == 7);
    CHECK(of.folders.empty());
    CHECK(of.max_folders == std::nullopt);

    config.download.max_concurrent_per_folder = 2;
    config.download.parallel_folder_count = 3;
    config.folders["own"] = Folder{.max_concurrent = 5};
    config.folders["plain"] = Folder{};
    config.folders["none"] = Folder{.max_concurrent = 0};
    of = limitsOf(config);
    CHECK(of.per_folder == 2);
    CHECK(of.folders == std::map<std::string, uint32_t>{{"own", 5}, {"plain", 2}, {"none", 0}});
    CHECK(of.max_folders == 3);
}

}  // namespace
}  // namespace dwso
