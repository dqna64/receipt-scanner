#pragma once

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The numbers behind the Insights page (spec Insights). Only reviewed receipts count, and amounts
// in different currencies are never added up, except in combined(). What counts as spend or income,
// with which sign and when, is decided in the SQL views, not here: an item linked to others counts with
// them (see v_category_amounts).
namespace receipt_scanner::stats {

using Parameters = std::function<std::string(const std::string &)>; // a query parameter, or ""

// Dates, inclusive; an open end is unlimited. A receipt without a date is in no period, and
// undatedReceipts() lists those.
struct Period {
  std::optional<std::string> from;
  std::optional<std::string> to;

  // From ?from= and ?to=. Throws ValidationError.
  static Period parse(const Parameters &parameter);
  // The Australian financial year that ends in `endYear`: 2027 is July 2026 to June 2027.
  static Period financialYear(int endYear);
};

struct MonthTotals {
  std::string currency;
  std::string month; // "2026-12"
  int64_t spendCents;
  int64_t incomeCents;
};

struct CombinedTotals {
  std::vector<MonthTotals> months; // all in AUD
  int64_t receiptsWithoutRate;     // left out: foreign, and without an exchange rate
};

struct CategoryTotal {
  std::string currency;
  std::string side; // spend or income
  std::optional<int64_t> categoryId;
  bool isReimbursement; // without a category: money paid back that nothing says what for
  int64_t amountCents;
};

struct TrendFilter {
  std::optional<std::string> merchant; // in any case
  std::optional<int64_t> categoryId;
};

struct PaymentMethodTotal {
  std::string currency;
  std::optional<int64_t> paymentMethodId;
  int64_t debitCents;  // money out: what a bank statement lists as debits
  int64_t creditCents; // money in
  int64_t numReceipts;
};

struct DeductibleReceipt {
  int64_t id;
  std::string purchaseDate;
  std::optional<std::string> merchant;
  std::string currency;
  int64_t amountCents; // negative for money paid back
};

class StatsService {
public:
  explicit StatsService(drogon::orm::DbClientPtr db) : db_(std::move(db)) {}

  // Spend and income per currency and month; months without either are left out.
  drogon::Task<std::vector<MonthTotals>> monthly(int64_t userId, Period period);
  // The same in AUD across currencies, at the rates the user entered: approximate.
  drogon::Task<CombinedTotals> combined(int64_t userId, Period period);
  // Spend and income per category. Each side adds up to monthly()'s.
  drogon::Task<std::vector<CategoryTotal>> categories(int64_t userId, Period period);
  // Monthly spend on one merchant, category or both (incomeCents is 0).
  drogon::Task<std::vector<MonthTotals>> trend(int64_t userId, Period period, TrendFilter filter);
  // What went through each payment method, transfers included, to check against its statement: always
  // on the receipts' own dates.
  drogon::Task<std::vector<PaymentMethodTotal>> paymentMethods(int64_t userId, Period period);
  // The purchases marked tax deductible, and the refunds and reimbursements linked to them, which
  // reduce the total. Oldest first, each on its own date.
  drogon::Task<std::vector<DeductibleReceipt>> deductibles(int64_t userId, Period period);
  // Reviewed receipts without a date, which every other number here misses.
  drogon::Task<std::vector<int64_t>> undatedReceipts(int64_t userId);

private:
  drogon::orm::DbClientPtr db_;
};

} // namespace receipt_scanner::stats
