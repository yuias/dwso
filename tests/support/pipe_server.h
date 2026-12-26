#ifndef DWSO_TESTS_SUPPORT_PIPE_SERVER_H_
#define DWSO_TESTS_SUPPORT_PIPE_SERVER_H_

#include <windows.h>

#include <wil/resource.h>

#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dwso::testing {

// A name that no other test and no dwso uses.
std::string testPipeName();

// The server end of a pipe, played by a function on a thread of its own. It serves one connection after another with
// one instance, so another client finds the pipe busy while one is served.
class PipeServer {
public:
    // One connection. Its calls fail when the server is destroyed.
    class Connection {
    public:
        // The next line without its line feed. Empty when the client has closed.
        std::optional<std::string> readLine();
        // False when the client no longer takes the data.
        bool write(std::string_view data);
        // Returns when the client has read what was written, or has closed. Only the client ends this wait.
        void flush() { FlushFileBuffers(pipe_); }
        void waitForClose();

    private:
        friend class PipeServer;
        Connection(PipeServer& server, HANDLE pipe) : server_(server), pipe_(pipe) {}

        PipeServer& server_;
        HANDLE pipe_;
        std::string read_;  // not yet returned
    };

    // `serve` runs on the thread of the server for each client. The connection is closed when it returns.
    PipeServer(std::string_view name, std::function<void(Connection&)> serve);
    ~PipeServer();
    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    // The lines that the connections have read, in their order.
    std::vector<std::string> lines() const;

private:
    wil::unique_hfile createInstance() const;
    // Waits for an overlapped operation on `pipe`. False when it failed or the server is being destroyed.
    bool finish(HANDLE pipe, OVERLAPPED& overlapped, BOOL started, DWORD& count);
    void run();

    std::wstring name_;
    std::function<void(Connection&)> serve_;
    wil::unique_event stop_{wil::EventOptions::ManualReset};
    wil::unique_event done_{wil::EventOptions::ManualReset};  // of the overlapped operations
    wil::unique_hfile pipe_;
    mutable std::mutex mutex_;
    std::vector<std::string> lines_;
    std::thread thread_;
};

}  // namespace dwso::testing

#endif  // DWSO_TESTS_SUPPORT_PIPE_SERVER_H_
