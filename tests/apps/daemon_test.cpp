// `dwso --headless` as a process, and what the commands do beside it.

#include <windows.h>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "apps/daemon_setup.h"
#include "support/test_server.h"

namespace dwso {
namespace {

namespace fs = std::filesystem;
using testing::DaemonSetup;
using testing::DwsoRun;
using testing::PipeServer;
using testing::Resource;
using testing::TestServer;
using testing::waitUntil;

void writeScript(const DaemonSetup& setup, std::string_view name, std::string_view source) {
    fs::create_directory(setup.config / "scripts");
    std::ofstream(setup.config / "scripts" / name) << source;
}

// As the key Ctrl+C or Ctrl+Break in the console of the daemon.
void pressControl(const DaemonSetup& setup, uint32_t pid, const std::wstring& key) {
    testing::Process sender({.program = fs::path(u8"" DWSO_SEND_CTRL),
                             .arguments = {std::to_wstring(pid), key},
                             .working_directory = setup.work.path(),
                             .environment = testing::currentEnvironment()});
    REQUIRE(sender.wait() == 0u);
}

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

TEST_CASE("script reload and script disable change what the running daemon does with the next download") {
    TestServer server;
    for (const char* path : {"/first.bin", "/second.bin", "/third.bin"}) server.serve(path, Resource{.size = 100});
    const DaemonSetup setup;
    fs::create_directory(setup.config / "scripts");
    // The examples of the documentation run beside the script of the test.
    for (const auto& example : fs::directory_iterator(fs::path(u8"" DWSO_TEST_DATA_DIR) / "scripts")) {
        fs::copy_file(example.path(), setup.config / "scripts" / example.path().filename());
    }
    // With a const at its top level, which cannot be declared twice in one JavaScript realm.
    const auto write = [&setup](std::string_view value) {
        writeScript(setup, "own.js",
                    std::format("const value = '{}';\n"
                                "dwso.on('beforeRequest', e => {{ e.headers['X-Script'] = value; }});\n"
                                "dwso.on('completed', e => {{ e.moveToPath = 'moved'; }});\n",
                                value));
    };
    write("first");
    const auto daemon = setup.startDaemon();
    const auto download = [&](const std::string& path) {
        const Uuid id = setup.add(server.url(path), "auto");
        CHECK(setup.ask<response::Waited>(request::Wait{.id = id}).outcome == WaitOutcome::Completed);
    };

    download("/first.bin");
    write("second");
    const DwsoRun reload = setup.run({L"script", L"reload"});
    download("/second.bin");
    const DwsoRun disable = setup.run({L"script", L"disable", L"own.js"});
    download("/third.bin");
    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 0u);

    const std::string log = setup.logged();
    INFO(log);
    INFO(reload.errors << disable.errors);
    CHECK(reload.code == 0u);
    CHECK(disable.code == 0u);
    // A HEAD and a GET for each download.
    const auto requests = server.requests();
    REQUIRE(requests.size() == 6);
    CHECK(requests[0].header("X-Script") == "first");
    CHECK(requests[1].header("X-Script") == "first");
    CHECK(requests[2].header("X-Script") == "second");
    CHECK(requests[3].header("X-Script") == "second");
    CHECK_FALSE(requests[4].header("X-Script"));
    CHECK_FALSE(requests[5].header("X-Script"));
    CHECK(testing::readFile(setup.downloads / "moved" / "first.bin") == TestServer::content(0, 100));
    CHECK(testing::readFile(setup.downloads / "moved" / "second.bin") == TestServer::content(0, 100));
    CHECK(testing::readFile(setup.downloads / "third.bin") == TestServer::content(0, 100));
    CHECK_FALSE(log.contains("Failed to load script"));
    CHECK_FALSE(log.contains("Script execution error"));
}

TEST_CASE("A script that loops past timeout_secs is logged as stopped, and the download completes") {
    TestServer server;
    server.serve("/file.bin", Resource{.size = 100});
    const DaemonSetup setup;
    setup.writeConfig("[scripts]\ntimeout_secs = 1\n");
    writeScript(setup, "loop.js", "dwso.on('beforeRequest', () => { while (true) {} });");
    const auto daemon = setup.startDaemon();

    const Uuid id = setup.add(server.url("/file.bin"), "auto");
    CHECK(setup.ask<response::Waited>(request::Wait{.id = id}).outcome == WaitOutcome::Completed);
    setup.ask<response::Ok>(request::Shutdown{});
    CHECK(daemon->wait() == 0u);

    const std::string log = setup.logged();
    INFO(log);
    CHECK(log.contains("Script execution error in loop.js: ran longer than 1 s"));
    CHECK(testing::readFile(setup.downloads / "file.bin") == TestServer::content(0, 100));
}

TEST_CASE("Ctrl+C while a script loops ends the daemon with 0 after its last save") {
    const DaemonSetup setup;
    // Without a time limit, so that only the end of the daemon can end the loop.
    setup.writeConfig("[scripts]\ntimeout_secs = 0\n");
    // What a handler logs is written when it returns, so a first one tells that the looping one is next.
    writeScript(setup, "loop.js",
                "dwso.on('beforeRequest', () => { dwso.log('looping'); });\n"
                "dwso.on('beforeRequest', () => { while (true) {} });\n");
    const auto daemon = setup.startDaemon();
    const auto pong = setup.ask<response::Pong>(request::Ping{});
    const Uuid id = setup.add("http://127.0.0.1:9/file.bin", "auto");
    REQUIRE(waitUntil([&setup] { return setup.logged().contains("[Script] loop.js: looping"); }));

    pressControl(setup, pong.pid, L"c");

    const auto code = daemon->wait();
    INFO(daemon->errorOutput());
    INFO(setup.logged());
    CHECK(code == 0u);
    const std::vector<DownloadTask> queue = setup.queue();
    REQUIRE(queue.size() == 1);
    CHECK(queue.front().id == id);
    CHECK(queue.front().status == DownloadStatus::Downloading);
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
    CHECK(log.contains("starting dwso " DWSO_VERSION " ("));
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

    pressControl(setup, pong.pid, key);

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
