#include "base/thread.h"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>

namespace dwso {
namespace {

constexpr size_t kFrameBytes = 4 * 1024 * 1024;

// Far more than the default stack of a program, which is 1 MiB, so that the program would end there.
[[clang::noinline]] int useLargeFrame() {
    std::array<volatile char, kFrameBytes> frame{};
    frame.front() = 1;
    frame.back() = 2;
    return frame.front() + frame.back();
}

TEST_CASE("A thread with a chosen stack runs a function that needs most of it in one frame") {
    int result = 0;
    Thread thread(2 * kFrameBytes, [&result] { result = useLargeFrame(); });
    thread.join();
    CHECK(result == 3);
}

}  // namespace
}  // namespace dwso
