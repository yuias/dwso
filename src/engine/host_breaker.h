#ifndef DWSO_ENGINE_HOST_BREAKER_H_
#define DWSO_ENGINE_HOST_BREAKER_H_

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "base/thread_check.h"

// The pausing of hosts whose downloads keep failing, and the delay before a retry.

namespace dwso {

enum class Admission {
    Free,    // the host is not paused
    Trial,   // the host is paused, and this download finds out whether it works again
    Refused  // the host is paused
};

// A host is paused after five failed downloads in a row. The first failure that comes more than 300 s after the last
// success counts as the first one of the row, and the success is forgotten then, so that the failures after it add up
// however late they come. 60 s after the pause began, one download is let through: its success ends the pause, and its
// failure makes the pause 60 s longer.
class HostBreaker {
public:
    using Time = std::chrono::steady_clock::time_point;

    Admission admit(const std::string& host, Time now);
    void success(const std::string& host, Time now);
    void failure(const std::string& host, Time now);
    // The trial ended without success or failure, so another download can be it.
    void giveBack(const std::string& host);

private:
    enum class State { Closed, Open, HalfOpen };
    struct Host {
        State state = State::Closed;
        uint32_t failures = 0;
        Time opened_at{};  // when the state became Open
        std::optional<Time> last_success = std::nullopt;
        bool trial = false;  // a trial runs, while the state is HalfOpen
    };

    std::map<std::string, Host> hosts_;
    ThreadCheck thread_;
};

// The seconds to wait after failure number `failures` of a task, counted from 1: `base`, doubled with each further
// failure, at most 16 times. The largest number stands for anything larger.
uint64_t retryDelaySeconds(uint64_t base, uint32_t failures);

}  // namespace dwso

#endif  // DWSO_ENGINE_HOST_BREAKER_H_
