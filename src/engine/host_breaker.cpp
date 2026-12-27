#include "engine/host_breaker.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <string>

namespace dwso {
namespace {

constexpr uint32_t kThreshold = 5;
constexpr std::chrono::seconds kCooldown{60};
constexpr std::chrono::seconds kSuccessMemory{300};

}  // namespace

Admission HostBreaker::admit(const std::string& host, Time now) {
    thread_.check();
    const auto found = hosts_.find(host);
    if (found == hosts_.end()) return Admission::Free;
    Host& entry = found->second;
    switch (entry.state) {
        case State::Closed: return Admission::Free;
        case State::Open:
            if (now - entry.opened_at < kCooldown) return Admission::Refused;
            entry.state = State::HalfOpen;
            break;
        case State::HalfOpen:
            if (entry.trial) return Admission::Refused;
            break;
    }
    entry.trial = true;
    return Admission::Trial;
}

void HostBreaker::success(const std::string& host, Time now) {
    thread_.check();
    hosts_[host] = {.last_success = now};
}

void HostBreaker::failure(const std::string& host, Time now) {
    thread_.check();
    Host& entry = hosts_[host];
    if (entry.last_success && now - *entry.last_success > kSuccessMemory) {
        entry.failures = 0;
        // Kept, it would reset the count at every later failure, and the host could never be paused.
        entry.last_success.reset();
    }
    ++entry.failures;
    // A failure while the host is paused, of a download that ran already, does not make the pause longer.
    if (entry.state == State::HalfOpen || (entry.state == State::Closed && entry.failures >= kThreshold)) {
        entry.state = State::Open;
        entry.opened_at = now;
        entry.trial = false;
    }
}

void HostBreaker::giveBack(const std::string& host) {
    thread_.check();
    const auto found = hosts_.find(host);
    if (found != hosts_.end()) found->second.trial = false;
}

uint64_t retryDelaySeconds(uint64_t base, uint32_t failures) {
    const uint32_t doublings = std::min(failures == 0 ? 0 : failures - 1, 16U);
    if (base > (std::numeric_limits<uint64_t>::max() >> doublings)) return std::numeric_limits<uint64_t>::max();
    return base << doublings;
}

}  // namespace dwso
