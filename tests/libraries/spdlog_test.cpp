#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <sstream>
#include <string>
#include <type_traits>

static_assert(std::is_same_v<spdlog::memory_buf_t, std::string>, "spdlog is not using std::format");

TEST_CASE("spdlog writes a log line to memory") {
    std::ostringstream memory;
    spdlog::logger logger("test", std::make_shared<spdlog::sinks::ostream_sink_st>(memory));
    // The default line ending is that of the system.
    logger.set_formatter(std::make_unique<spdlog::pattern_formatter>("[%l] %v", spdlog::pattern_time_type::utc, "\n"));

    logger.info("{} of {:>3}: {}", 1, 25, "ファイル");
    logger.debug("below the level");

    CHECK(memory.str() == "[info] 1 of  25: ファイル\n");
}
