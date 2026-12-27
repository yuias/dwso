#include "session/publish_rule.h"

#include <optional>

namespace dwso {

std::optional<TimePoint> nextBuild(const PublishState& state, TimePoint now) {
    if (state.dirty) return state.urgent || !state.last_end ? now : *state.last_end + kBuildGap;
    if (state.active && state.last_end) return *state.last_end + kActivePeriod;
    return std::nullopt;
}

}  // namespace dwso
