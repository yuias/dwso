#ifndef DWSO_BASE_TIME_H_
#define DWSO_BASE_TIME_H_

#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace dwso {

using Timestamp = std::chrono::sys_time<std::chrono::nanoseconds>;

Timestamp now();

// `YYYY-MM-DDThh:mm:ss`, then 0, 3, 6 or 9 digits of the second, then `Z`.
std::string formatTimestamp(Timestamp time);

// Also reads an offset from UTC. Refuses a time that Timestamp cannot hold, outside the years 1677 to 2262.
std::optional<Timestamp> parseTimestamp(std::string_view text);

}  // namespace dwso

#endif  // DWSO_BASE_TIME_H_
