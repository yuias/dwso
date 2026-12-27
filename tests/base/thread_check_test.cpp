#include "base/thread_check.h"

#include <catch2/catch_test_macros.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>

#include "support/process.h"
#include "support/temp_dir.h"

namespace dwso {
namespace {

// The tag is the label of the tests that start a program.
TEST_CASE("A use of a ThreadCheck on another thread ends the program when threads are checked", "[programs]") {
    const testing::TempDir temp;
    testing::Process process({.program = DWSO_THREAD_CHECK_MISUSE,
                              .arguments = {},
                              .working_directory = temp.path(),
                              .environment = testing::currentEnvironment()});

    const std::optional<uint32_t> code = process.wait();

    REQUIRE(code.has_value());
#ifdef DWSO_THREAD_CHECKS
    CHECK(*code != 0);
    CHECK(process.errorOutput().contains("does not belong to"));
#else
    CHECK(*code == 0);
    CHECK(process.errorOutput().empty());
#endif
}

TEST_CASE("A ThreadCheck passes on the thread that bound it") {
    ThreadCheck check;
    std::thread([&] {
        check.bind();
        check.check();
    }).join();
    check.bind();
    check.check();
}

}  // namespace
}  // namespace dwso
