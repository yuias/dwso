#ifndef DWSO_SESSION_CONTROLLER_H_
#define DWSO_SESSION_CONTROLLER_H_

#include <asio/awaitable.hpp>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "base/paths.h"
#include "base/thread_check.h"
#include "base/time.h"
#include "contract/event.h"
#include "contract/intent.h"
#include "engine/engine.h"
#include "model/task.h"

// The link between a window and the engine: it runs the intents of the window one after the other and keeps the window
// supplied with snapshots.

namespace dwso {

struct ControllerOptions {
    ConfigDir config_dir;
    // Gets the events, on the engine thread. It does not wait.
    std::function<void(UiEvent)> sink{};
    // The folder that the user has selected, on the engine thread; for HostOptions::default_folder.
    std::function<void(std::string)> select_folder = [](const std::string& /*folder*/) {};
    // Opens a folder that exists, on the thread for the files of the engine.
    std::function<bool(const std::filesystem::path&)> open_folder = [](const std::filesystem::path& /*folder*/) {
        return false;
    };
    std::function<Timestamp()> now = dwso::now;  // for the elapsed time of a download
    std::function<void(LogLevel, std::string)> log = [](LogLevel /*level*/, const std::string& /*message*/) {};
    std::chrono::milliseconds stop_limit = std::chrono::seconds(3);
    // For tests: awaited on the engine thread before each intent is run.
    std::function<asio::awaitable<void>(const Intent&)> before_intent{};
};

// Made, used and destroyed on the window thread. All that it holds besides that belongs to the engine thread. The
// engine and the sink outlive it.
class Controller {
public:
    Controller(Engine& engine, ControllerOptions options);  // the first event is a snapshot
    ~Controller();                                          // stop()
    Controller(const Controller&) = delete;
    Controller& operator=(const Controller&) = delete;

    // Does not wait. The intents are run in the order in which they are sent. Does nothing after stop().
    void send(Intent intent);
    // Before Engine::shutdown. Runs the intents that were sent, for at most `stop_limit`. When it has returned, nothing
    // of the controller uses the engine or calls a function of the options, also when an intent did not end. The one
    // exception: a folder that was asked for is still opened, when the thread for files gets to it later.
    void stop();

private:
    class Core;

    Engine& engine_;
    std::shared_ptr<Core> core_;  // shared with every coroutine of the controller, which can outlive it
    bool stopped_ = false;
    ThreadCheck window_thread_;
};

}  // namespace dwso

#endif  // DWSO_SESSION_CONTROLLER_H_
