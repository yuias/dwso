#ifndef DWSO_TESTS_APPS_DAEMON_SETUP_H_
#define DWSO_TESTS_APPS_DAEMON_SETUP_H_

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "model/messages.h"
#include "model/queue_file.h"
#include "model/task.h"
#include "platform/windows/pipe_client.h"
#include "support/bridge_process.h"
#include "support/dwso_process.h"
#include "support/pipe_server.h"
#include "support/temp_dir.h"

namespace dwso::testing {

// The config directory of one test, with a folder for downloads in it that wait to be started, which is the default
// one, and a folder `auto` whose downloads start by themselves.
struct DaemonSetup {
    TempDir work{bridgeWorkRoot()};
    std::filesystem::path config = work.file(u8"config-設定");
    std::filesystem::path downloads = work.file(u8"downloads-保存");
    std::string pipe = testPipeName();

    DaemonSetup() {
        std::filesystem::create_directory(config);
        writeConfig();
    }

    void writeConfig(std::string_view more = "") const {
        const std::u8string text = downloads.u8string();
        const std::string directory(text.begin(), text.end());
        std::ofstream(config / "config.toml") << std::format(
                "[download]\ndefault_directory = '{0}'\nretry_count = 0\n\n"
                "[folders.manual]\nname = \"default\"\nsave_path = '{0}'\nauto_start_downloads = false\n\n"
                "[folders.auto]\nname = \"auto\"\nsave_path = '{0}'\nauto_start_downloads = true\n\n{1}",
                directory, more);
    }

    DwsoOptions options(std::vector<std::wstring> arguments) const {
        return {.program = std::filesystem::path(u8"" DWSO_PROGRAM),
                .config = config,
                .pipe = pipe,
                .arguments = std::move(arguments)};
    }

    DwsoRun run(std::vector<std::wstring> arguments) const { return runDwso(options(std::move(arguments))); }

    // Returns when the daemon has said that it serves.
    std::unique_ptr<Process> startDaemon(std::vector<std::wstring> arguments = {L"--headless"}) const {
        std::unique_ptr<Process> daemon = startDwso(options(std::move(arguments)));
        daemon->closeInput();
        const bool serves = daemon->waitForOutput("dwso daemon running");
        INFO(daemon->errorOutput());
        REQUIRE(serves);
        return daemon;
    }

    // The reply of the daemon, which has to be of this kind.
    template <typename Reply>
    Reply ask(const Request& request) const {
        const auto reply = sendRequest(pipe, request, std::chrono::seconds(20));
        REQUIRE(reply);
        if (const auto* error = std::get_if<response::Error>(&*reply)) UNSCOPED_INFO(error->message);
        REQUIRE(std::holds_alternative<Reply>(*reply));
        return std::get<Reply>(*reply);
    }

    Uuid add(const std::string& url, const std::string& folder = "default") const {
        const auto added = ask<response::Added>(request::Add{.url = url, .folder = folder});
        REQUIRE(added.added.size() == 1);
        return added.added.front().id;
    }

    // The bytes that the daemon says it has of a download.
    uint64_t received(Uuid id) const { return ask<response::Task>(request::Get{.id = id}).task.downloaded; }

    std::vector<DownloadTask> queue() const {
        const auto tasks = QueueFile(config / "queue.json").load();
        REQUIRE(tasks);
        return *tasks;
    }

    // The lines of the application log, of whatever day.
    std::string logged() const {
        std::string text;
        std::error_code missing;
        for (const auto& entry : std::filesystem::directory_iterator(config / "logs", missing)) {
            if (entry.path().filename().string().starts_with("app-")) text += readFile(entry.path());
        }
        return text;
    }
};

// Waits for what another process or another thread does. False when it did not happen at all.
inline bool waitUntil(const std::function<bool()>& holds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!holds()) {
        if (std::chrono::steady_clock::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

}  // namespace dwso::testing

#endif  // DWSO_TESTS_APPS_DAEMON_SETUP_H_
