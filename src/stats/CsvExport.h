#pragma once

#include "stats/StatsService.h"

#include <string>
#include <vector>

// The reviewed transactions of a period as CSV files for a spreadsheet or an accountant. Receipts
// and items are two files, joined by receipt_id: in a single one, every item's row would repeat its
// receipt's total, and adding up that column would count it several times.
namespace receipt_scanner::stats {

// One CSV line, CRLF included.
std::string csvLine(const std::vector<std::string> &fields);
// Text that someone else wrote, such as a merchant's name. A spreadsheet would run text starting
// with =, +, - or @ as a formula, so that gets a leading apostrophe.
std::string csvText(const std::string &text);

class CsvExport {
public:
  explicit CsvExport(drogon::orm::DbClientPtr db) : db_(std::move(db)) {}

  // tax_deductible_amount is what the receipt adds to the tax total, negative for money paid back, so
  // the column adds up to that total per currency.
  drogon::Task<std::string> receipts(int64_t userId, Period period);
  // linked_to_items is what the item was for, as "12 milk; 15 bread". It has names besides the ids,
  // because those items may be outside the period and so not in the file.
  drogon::Task<std::string> items(int64_t userId, Period period);

private:
  drogon::orm::DbClientPtr db_;
};

} // namespace receipt_scanner::stats
