#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace receipt_scanner::receipts {

// The interval_unit domain. Postgres keeps its own copy in recurring_transactions_interval_unit_check;
// recurring_test.cpp fails if the two drift apart.
inline constexpr std::array<std::string_view, 4> kIntervalUnits{"day", "week", "month", "year"};

// "YYYY-MM-DD" <-> date. parseDate needs a string that json_input::date or Postgres produced.
std::chrono::sys_days parseDate(const std::string &text);
std::string formatDate(std::chrono::sys_days date);

// When the occurrences of a recurring transaction fall. Occurrence 1 is on `first`, and each later
// one is counted from `first` rather than from the one before it, so month ends don't drift: monthly
// from 31 Jan gives 28 Feb, then 31 Mar.
struct RecurrenceSchedule {
  std::chrono::sys_days first;
  int64_t intervalN;
  std::string intervalUnit; // one of kIntervalUnits
  std::optional<std::chrono::sys_days> endDate{}; // no occurrence after this day
  std::optional<int64_t> total{};                 // no occurrence past this many

  // Ignores endDate and total.
  std::chrono::sys_days dateOf(int64_t ordinal) const;
  // How many occurrences fall on or before `day`.
  int64_t countBy(std::chrono::sys_days day) const;
  // Whether no occurrence comes after the first `count`.
  bool endsAfter(int64_t count) const;
};

} // namespace receipt_scanner::receipts
