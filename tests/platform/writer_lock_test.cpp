// The writer lock of a config directory. A thread that takes it twice gets it twice, so another thread stands for
// another dwso.

#include "platform/windows/writer_lock.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <thread>

#include "base/paths.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

using namespace std::chrono_literals;

// Whether another thread gets the lock without waiting. It releases it before it ends.
bool takenByAnotherThread(const ConfigDir& dir) {
    bool asked = false;
    bool taken = false;
    std::thread([&] {
        const auto lock = WriterLock::tryTake(dir, 0ms);
        asked = lock.has_value();
        taken = asked && lock->has_value();
    }).join();
    REQUIRE(asked);
    return taken;
}

TEST_CASE("A writer lock that another thread holds is not taken") {
    const testing::TempDir temp;
    const ConfigDir dir = resolveConfigDir({.override_dir = temp.path()}).value();
    const auto held = WriterLock::tryTake(dir, 0ms);
    REQUIRE(held);
    REQUIRE(held->has_value());

    CHECK_FALSE(takenByAnotherThread(dir));
}

TEST_CASE("A writer lock is free after its release") {
    const testing::TempDir temp;
    const ConfigDir dir = resolveConfigDir({.override_dir = temp.path()}).value();
    {
        const auto held = WriterLock::tryTake(dir, 0ms);
        REQUIRE(held);
        REQUIRE(held->has_value());
    }

    CHECK(takenByAnotherThread(dir));
}

}  // namespace
}  // namespace dwso
