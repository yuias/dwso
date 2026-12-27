#include <windows.h>

#include <chrono>
#include <optional>

#include "base/time.h"

namespace dwso {

std::optional<std::chrono::year_month_day> windowsLocalDate(Timestamp time) {
    const auto day = std::chrono::floor<std::chrono::days>(time);
    const std::chrono::year_month_day date(day);
    const std::chrono::hh_mm_ss clock(std::chrono::floor<std::chrono::seconds>(time - day));
    const SYSTEMTIME utc{.wYear = static_cast<WORD>(static_cast<int>(date.year())),
                         .wMonth = static_cast<WORD>(static_cast<unsigned>(date.month())),
                         .wDayOfWeek = 0,
                         .wDay = static_cast<WORD>(static_cast<unsigned>(date.day())),
                         .wHour = static_cast<WORD>(clock.hours().count()),
                         .wMinute = static_cast<WORD>(clock.minutes().count()),
                         .wSecond = static_cast<WORD>(clock.seconds().count()),
                         .wMilliseconds = 0};
    SYSTEMTIME local{};
    if (!SystemTimeToTzSpecificLocalTimeEx(nullptr, &utc, &local)) return std::nullopt;
    return std::chrono::year(local.wYear) / std::chrono::month(local.wMonth) / std::chrono::day(local.wDay);
}

}  // namespace dwso
