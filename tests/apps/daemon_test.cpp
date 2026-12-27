// `dwso --headless` as a process, and what the commands do beside it.

#include <windows.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "apps/daemon_setup.h"
#include "support/test_server.h"

namespace dwso {
namespace {

namespace fs = std::filesystem;
using testing::DaemonSetup;
using testing::PipeServer;
using testing::Resource;
using testing::TestServer;
using testing::waitUntil;

TEST_CASE("The daemon downloads what it is given, and the queue is on the disk when its name is free") {
    TestServer server;
    server.serve("/file.bin", Resource{.size = 3000});
    server.serve("/slow.bin", Resource{.size = 1000, .stall_at = 100, .resumable = true});
    const DaemonSetup setup;
    const auto daemon = setup.startDaemon();

    const auto pong = setup.ask<response::Pong>(request::Ping{});
    CHECK(daemon->output() == std::format("dwso daemon running (pid {}, pipe {})\n", pong.pid, setup.pipe));
    const auto status = setup.ask<response::Status>(request::Status{});
    CHECK(status.status.pid == pong.pid);
    CHECK(status.status.pipe_name == setup.pipe);
    const Uuid waiting = setup.add(server.url("/waiting.bin"));
    const Uuid downloaded = setup.add(server.url("/file.bin"), "auto");
    CHECK(setup.ask<response::Waited>(request::Wait{.id = downloaded}).outcome == WaitOutcome::Completed);
    CHECK(testing::readFile(setup.downloads / "file.bin") == TestServer::content(0, 3000));
    const Uuid running = setup.add(server.url("/slow.bin"), "auto");
    REQUIRE(waitUntil([&setup, running] { return setup.received(running) == 100; }));
    // Nothing that is saved at once happens here, so only the last save can write the new number.
    server.resume();
    REQUIRE(waitUntil([&setup, running] { return setup.received(running) == 200; }));

    setup.ask<response::Ok>(request::Shutdown{});
    REQUIRE(waitUntil([&setup] { return probeDaemon(setup.pipe).kind == DaemonProbe::Kind::NotRunning; }));
    const std::vector<DownloadTask> queue = setup.queue();
    REQUIRE(queue.size() == 2);
    // In the order of the keys of their folders.
    CHECK(queue[0].id == running);
    CHECK(queue[0].downloaded == 200);
    CHECK(queue[1].id == waiting);
    CHECK(queue[1].status == DownloadStatus::Pending);
    CHECK(daemon->wait() == 0u);
}

TEST_CASE("A daemon whose config.toml does not load refuses a change of the queue") {
    const DaemonSetup setup;
    const std::string broken = "[download]\nretry_count = = 1\n";
    std::ofstream(setup.config / "config.toml", std::ios::binary) << broken;
    const auto daemon = setup.startDaemon();

    const auto error = setup.ask<response::Error>(request::Add{.url = "http://127.0.0.1:9/a.bin"});
    CHECK(error.message == "config.toml could not be loaded; fix it first");

    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 0u);
    CHECK(daemon->errorOutput().contains("config.toml"));
    CHECK(testing::readFile(setup.config / "config.toml") == broken);
    CHECK_FALSE(fs::exists(setup.config / "queue.json"));
}

TEST_CASE("A daemon whose last save fails ends with 1") {
    const DaemonSetup setup;
    const auto daemon = setup.startDaemon();
    // A directory in the place of the file lets every save fail.
    fs::create_directory(setup.config / "queue.json");
    setup.add("http://127.0.0.1:9/a.bin");

    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 1u);
    CHECK(daemon->errorOutput().contains("Error: failed to save the queue: "));
}

TEST_CASE("The daemon runs a script that sets a header, and script list lists it") {
    TestServer server;
    server.serve("/file.bin", Resource{.size = 100});
    const DaemonSetup setup;
    fs::create_directory(setup.config / "scripts");
    std::ofstream(setup.config / "scripts" / "header.js")
            << "dwso.on('beforeRequest', function (e) { e.headers['X-Script'] = 'yes'; });";
    const auto daemon = setup.startDaemon();

    const Uuid id = setup.add(server.url("/file.bin"), "auto");
    CHECK(setup.ask<response::Waited>(request::Wait{.id = id}).outcome == WaitOutcome::Completed);
    const testing::DwsoRun listed = setup.run({L"script", L"list"});

    CHECK(listed.code == 0u);
    CHECK(listed.output.contains("header.js"));
    const auto requests = server.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[0].header("X-Script") == "yes");
    CHECK(requests[1].header("X-Script") == "yes");
    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 0u);
}

TEST_CASE("The log of the daemon tells of the start, a download and the stop, and holds no credential") {
    TestServer server;
    server.serve("/file.bin", Resource{.size = 100});
    const DaemonSetup setup;
    const auto daemon = setup.startDaemon({L"-v", L"--headless"});

    const auto added = setup.ask<response::Added>(request::Add{
            .url = server.url("/file.bin?token=SECRET"), .folder = "auto", .headers = {{"Cookie", "sid=SECRET"}}});
    REQUIRE(added.added.size() == 1);
    const auto waited = setup.ask<response::Waited>(request::Wait{.id = added.added.front().id});
    CHECK(waited.outcome == WaitOutcome::Completed);
    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 0u);

    const std::string log = setup.logged();
    CHECK(log.contains("starting dwso 0.1.0 ("));
    CHECK(log.contains("daemon running on "));
    CHECK(log.contains("download completed: file.bin ("));
    CHECK(log.contains(R"("msg":"daemon stopped")"));
    CHECK_FALSE(log.contains("SECRET"));
}

TEST_CASE("The bridge of this version adds a link to the daemon") {
    const DaemonSetup setup;
    const auto daemon = setup.startDaemon();
    const std::string url = "http://127.0.0.1:9/link.bin";

    const std::wstring pipe(setup.pipe.begin(), setup.pipe.end());
    const testing::BridgeRun bridge =
            testing::runBridge(fs::path(u8"" DWSO_BRIDGE), setup.work, setup.config,
                               testing::frame(R"({"type":"add_url","url":")" + url + R"("})"), {{L"DWSO_PIPE", pipe}});
    INFO(bridge.errors);
    CHECK(bridge.code == 0u);
    CHECK(bridge.answers == std::vector<std::string>{R"({"type":"ok","message":"URL queued: )" + url + R"("})"});
    const auto listed = setup.ask<response::Tasks>(request::List{});
    REQUIRE(listed.tasks.size() == 1);
    CHECK(listed.tasks.front().url == url);
}

TEST_CASE("Ctrl+C and Ctrl+Break end the daemon with 0 after its last save") {
    const std::wstring key = GENERATE(std::wstring(L"c"), std::wstring(L"break"));
    CAPTURE(key == L"c");
    TestServer server;
    server.serve("/slow.bin", Resource{.size = 1000, .stall_at = 100});
    const DaemonSetup setup;
    const auto daemon = setup.startDaemon();
    const auto pong = setup.ask<response::Pong>(request::Ping{});
    const Uuid id = setup.add(server.url("/slow.bin"), "auto");
    // The number of bytes is written every 30 s and at the end, so the file has it only after a last save.
    REQUIRE(waitUntil([&setup, id] { return setup.received(id) == 100; }));

    testing::Process sender({.program = fs::path(u8"" DWSO_SEND_CTRL),
                             .arguments = {std::to_wstring(pong.pid), key},
                             .working_directory = setup.work.path(),
                             .environment = testing::currentEnvironment()});
    REQUIRE(sender.wait() == 0u);

    CHECK(daemon->wait() == 0u);
    const std::vector<DownloadTask> queue = setup.queue();
    REQUIRE(queue.size() == 1);
    CHECK(queue.front().status == DownloadStatus::Downloading);
    CHECK(queue.front().downloaded == 100);
}

TEST_CASE("A command beside a holder of the pipe that does not answer ends with 5") {
    const DaemonSetup setup;
    const PipeServer holder(setup.pipe, [](PipeServer::Connection& connection) {
        connection.readLine();
        connection.waitForClose();
    });

    const testing::DwsoRun run = setup.run({L"list"});
    CHECK(run.code == 5u);
    CHECK(run.errors.starts_with("Error: daemon unreachable: "));
}

TEST_CASE("daemon stop followed at once by add keeps the tasks of both") {
    TestServer server;
    server.serve("/first.bin", Resource{.size = 1000, .stall_at = 100});
    const DaemonSetup setup;
    const auto daemon = setup.startDaemon();
    // A running download, so that the daemon has something to save when it ends.
    const Uuid running = setup.add(server.url("/first.bin"), "auto");
    REQUIRE(waitUntil([&setup, running] { return setup.received(running) == 100; }));

    const testing::DwsoRun stop = setup.run({L"daemon", L"stop"});
    CHECK(stop.code == 0u);
    CHECK(stop.output == "dwso daemon stopped\n");
    const testing::DwsoRun add = setup.run({L"add", L"-q", L"http://127.0.0.1:9/second.bin"});
    CHECK(add.code == 0u);

    const std::vector<DownloadTask> queue = setup.queue();
    REQUIRE(queue.size() == 2);
    CHECK(queue[0].id == running);
    CHECK(queue[1].url == "http://127.0.0.1:9/second.bin");
    CHECK(daemon->wait() == 0u);
}

}  // namespace
}  // namespace dwso
