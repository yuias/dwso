#ifndef DWSO_SESSION_PUBLISH_RULE_H_
#define DWSO_SESSION_PUBLISH_RULE_H_

#include <chrono>
#include <optional>

// When the next snapshot is built.

namespace dwso {

using TimePoint = std::chrono::steady_clock::time_point;

// The shortest time from one build to the next, so that a burst of download events does not build for each of them.
inline constexpr std::chrono::milliseconds kBuildGap{250};
// Elapsed time and speed change without any event, so a snapshot with a run is built again after this time.
inline constexpr std::chrono::milliseconds kActivePeriod{1000};

struct PublishState {
    bool dirty = true;    // something changed since the last build began
    bool urgent = false;  // a change that the user waits for, a new focus
    bool active = false;  // the last snapshot has a run
    std::optional<TimePoint> last_end{};
};

// Nothing: only a change makes the next build due.
std::optional<TimePoint> nextBuild(const PublishState& state, TimePoint now);

}  // namespace dwso

#endif  // DWSO_SESSION_PUBLISH_RULE_H_
