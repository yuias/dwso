#include "platform/windows/console.h"

#include <windows.h>

#include <wil/resource.h>

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <string>
#include <string_view>
#include <thread>

namespace dwso {
namespace {

struct Pipe {
    wil::unique_handle read;
    wil::unique_handle write;

    Pipe() { REQUIRE(CreatePipe(read.put(), write.put(), nullptr, 0)); }
};

TEST_CASE("Text to a pipe is UTF-8 with the line feeds as they are") {
    const Pipe pipe;
    const std::string_view text = "⬇ ファイル.zip\nsecond\n";
    CHECK(writeText(pipe.write.get(), text));
    std::array<char, 256> buffer{};
    DWORD count = 0;
    REQUIRE(ReadFile(pipe.read.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr));
    CHECK(std::string_view(buffer.data(), count) == text);
}

TEST_CASE("Text to a pipe whose reader has closed is not written, without an exception") {
    Pipe pipe;
    pipe.read.reset();
    CHECK_FALSE(writeText(pipe.write.get(), "line\n"));
    CHECK_FALSE(writeText(pipe.write.get(), "line\n"));
}

TEST_CASE("A missing standard handle is no error") {
    CHECK(writeText(nullptr, "line\n"));
    CHECK(writeText(INVALID_HANDLE_VALUE, "line\n"));
}

TEST_CASE("The stop event is set by another thread") {
    StopEvent stop;
    CHECK_FALSE(stop.waitFor(std::chrono::milliseconds(0)));
    std::jthread other([&stop] { stop.set(); });
    stop.wait();
    CHECK(stop.waitFor(std::chrono::milliseconds(0)));
}

TEST_CASE("A new stop event is not set") {
    {
        StopEvent stop;
        stop.set();
    }
    const StopEvent again;
    CHECK_FALSE(again.waitFor(std::chrono::milliseconds(0)));
}

}  // namespace
}  // namespace dwso
