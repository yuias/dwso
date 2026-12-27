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

// The date of a Last-Modified header: `Wed, 21 Oct 2015 07:28:00 GMT`, or with an offset like `+0900` in the place of
// `GMT`. The name of the weekday is not compared with the date. Nothing for any other text.
std::optional<Timestamp> parseHttpDate(std::string_view text);

// The date of this moment in the time zone of the system.
std::chrono::year_month_day localDate(Timestamp time);

// The same as Windows itself computes it. Nothing when Windows cannot tell.
std::optional<std::chrono::year_month_day> windowsLocalDate(Timestamp time);

// `YYYY-MM-DD hh:mm:ss` in the time zone of the system, by the rules of Windows. The time
// in UTC, as formatTimestamp writes it, when Windows cannot tell.
std::string localTimeText(Timestamp time);

// How far local time is ahead of UTC at this moment, by the same rules. 0 when Windows cannot tell.
std::chrono::seconds localOffset(Timestamp time);

}  // namespace dwso

#endif  // DWSO_BASE_TIME_H_
