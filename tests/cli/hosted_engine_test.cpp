// What the daemon and the window share, in the test process: the control pipe and the writer lock are those of the
// test.

#include "cli/hosted_engine.h"

#include <asio/any_io_executor.hpp>
#include <asio/awaitable.hpp>
#include <asio/co_spawn.hpp>
#include <asio/use_future.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "base/file.h"
#include "cli/engine_fixture.h"
#include "model/messages.h"

namespace dwso {
namespace {

using testing::CliHome;

class FakePipe : public ControlPipe {
public:
    std::expected<void, ClaimError> claim(std::string_view /*name*/) override {
        steps.emplace_back("claim");
        return {};
    }

    void serve(const asio::any_io_executor& engine, PipeHandlers handlers) override {
        steps.emplace_back("serve");
        engine_ = engine;
        handlers_ = std::move(handlers);
    }

    asio::awaitable<void> stop(std::chrono::milliseconds /*limit*/) override {
        steps.emplace_back("stop");
        co_return;
    }

    void release() override { steps.emplace_back("release"); }

    // As a client of the pipe.
    Response ask(const Request& request) {
        return asio::co_spawn(engine_, handlers_.answer(request), asio::use_future).get();
    }

    std::vector<std::string> steps;  // read once the engine has ended, or before it serves

private:
    asio::any_io_executor engine_{};
    PipeHandlers handlers_{};
};

struct Hosted : CliHome {
    HostedContext context() {
        return {.engine = engine(),
                .pipe_name = std::string(R"(\\.\pipe\dwso-test-hosted)"),
                .pipe = pipe,
                .take_writer_lock =
                        [this](std::chrono::milliseconds /*wait*/) {
                            return std::expected<WriterHold, Error>(WriterHold(this, [](Hosted* /*hosted*/) {}));
                        },
                .request_stop = [] {},
                .log = log,
                .io = streams(),
                .ended = [](const std::optional<std::string>& save_error) { return save_error ? 1 : 0; }};
    }

    FakePipe pipe;
};

TEST_CASE("A queue that did not load refuses a start that asks for it, and is not changed") {
    Hosted hosted;
    hosted.write();
    const std::string queue = R"({"version": 2, "tasks": []})";
    REQUIRE(writeAtomic(hosted.directory.queueFile(), queue));
    HostedContext context = hosted.context();
    context.refuse_broken_files = true;
    bool ready = false;

    const auto code = runHosted(std::move(context), [&ready](Engine& /*engine*/) { ready = true; });

    REQUIRE_FALSE(code.has_value());
    CHECK(code.error().code == 1);
    CHECK(code.error().message.contains("queue.json"));
    CHECK_FALSE(ready);
    CHECK(hosted.pipe.steps == std::vector<std::string>{"claim", "release"});
    CHECK(testing::readFile(hosted.directory.queueFile()) == queue);
}

TEST_CASE("An add of the pipe that names no folder goes to the folder that the host names") {
    Hosted hosted;
    hosted.write();
    HostedContext context = hosted.context();
    context.default_folder = [] { return std::string("b"); };

    const auto code = runHosted(std::move(context), [&hosted](Engine& /*engine*/) {
        CHECK(std::holds_alternative<response::Added>(
                hosted.pipe.ask(request::Add{.url = "http://host.test/file.bin"})));
    });

    CHECK(code == 0);
    REQUIRE(hosted.queue().size() == 1);
    CHECK(hosted.queue().front().folder_id == "b");
}

}  // namespace
}  // namespace dwso
