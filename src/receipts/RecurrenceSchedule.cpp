#include "RecurrenceSchedule.h"

#include <algorithm>
#include <cstdio>

namespace receipt_scanner::receipts {

using namespace std::chrono;

namespace {

bool countsInDays(const std::string &unit) { return unit == "day" || unit == "week"; }

int64_t daysPerUnit(const std::string &unit) { return unit == "week" ? 7 : 1; }

int64_t monthsPerUnit(const std::string &unit) { return unit == "year" ? 12 : 1; }

} // namespace

sys_days parseDate(const std::string &text) {
  // From the right, since Postgres prints a year past 9999 with more digits.
  const auto size = text.size();
  return sys_days{year{std::stoi(text.substr(0, size - 6))} /
                  month{static_cast<unsigned>(std::stoi(text.substr(size - 5, 2)))} /
                  day{static_cast<unsigned>(std::stoi(text.substr(size - 2)))}};
}

std::string formatDate(sys_days date) {
  const year_month_day ymd{date};
  char buffer[32];
  std::snprintf(buffer, sizeof buffer, "%04d-%02u-%02u", static_cast<int>(ymd.year()),
                static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()));
  return buffer;
}

sys_days RecurrenceSchedule::dateOf(int64_t ordinal) const {
  const int64_t steps = (ordinal - 1) * intervalN;
  if (countsInDays(intervalUnit)) {
    return first + days{steps * daysPerUnit(intervalUnit)};
  }
  const year_month_day start{first};
  const auto target = year_month{start.year(), start.month()} + months{steps * monthsPerUnit(intervalUnit)};
  const auto lastDay = year_month_day{target / last}.day();
  return sys_days{target / std::min(start.day(), lastDay)};
}

int64_t RecurrenceSchedule::countBy(sys_days day) const {
  if (endDate) {
    day = std::min(day, *endDate);
  }
  if (day < first) {
    return 0;
  }
  int64_t steps = 0; // whole intervals between `first` and `day`
  if (countsInDays(intervalUnit)) {
    steps = (day - first).count() / (intervalN * daysPerUnit(intervalUnit));
  } else {
    const year_month_day start{first};
    const year_month_day end{day};
    const int64_t monthsApart = (int64_t{static_cast<int>(end.year())} - static_cast<int>(start.year())) * 12 +
                                static_cast<unsigned>(end.month()) - static_cast<unsigned>(start.month());
    steps = monthsApart / (intervalN * monthsPerUnit(intervalUnit));
    if (dateOf(steps + 1) > day) {
      --steps; // due later in the month that `day` is in
    }
  }
  return total ? std::min(steps + 1, *total) : steps + 1;
}

bool RecurrenceSchedule::endsAfter(int64_t count) const {
  return (total && count >= *total) || (endDate && dateOf(count + 1) > *endDate);
}

} // namespace receipt_scanner::receipts
