#include "StatsService.h"

#include "receipts/Errors.h"
#include "receipts/JsonInput.h"
#include "receipts/RowValues.h"

namespace receipt_scanner::stats {

namespace {

using receipts::row_values::optInt;
using receipts::row_values::optString;

// For queries that take the period as $2 and $3.
std::string inPeriod(const std::string &date) {
  return " " + date + " IS NOT NULL AND ($2::text IS NULL OR " + date + " >= $2::text::date) AND ($3::text IS NULL OR " +
         date + " <= $3::text::date) ";
}

// Sums rows of v_category_amounts per month.
const std::string kMonthSums = "to_char(counts_on, 'YYYY-MM') AS month, "
                               "COALESCE(round(SUM(amount_cents) FILTER (WHERE side = 'spend')), 0)::bigint AS spend, "
                               "COALESCE(round(SUM(amount_cents) FILTER (WHERE side = 'income')), 0)::bigint AS income ";

std::vector<MonthTotals> toMonths(const drogon::orm::Result &rows) {
  std::vector<MonthTotals> months;
  for (const auto &row : rows) {
    months.push_back(MonthTotals{row["currency"].as<std::string>(), row["month"].as<std::string>(),
                                 row["spend"].as<int64_t>(), row["income"].as<int64_t>()});
  }
  return months;
}

} // namespace

Period Period::parse(const Parameters &parameter) {
  const auto date = [&](const std::string &name) -> std::optional<std::string> {
    const auto text = parameter(name);
    if (text.empty()) {
      return std::nullopt;
    }
    return receipts::json_input::date(nlohmann::json(text), name);
  };
  Period period{date("from"), date("to")};
  if (period.from && period.to && *period.from > *period.to) {
    throw receipts::ValidationError("from must not be after to");
  }
  return period;
}

Period Period::financialYear(int endYear) {
  return Period{std::to_string(endYear - 1) + "-07-01", std::to_string(endYear) + "-06-30"};
}

drogon::Task<std::vector<MonthTotals>> StatsService::monthly(int64_t userId, Period period) {
  auto rows = co_await db_->execSqlCoro(
      "SELECT currency, " + kMonthSums + "FROM v_category_amounts WHERE user_id = $1 AND" +
          inPeriod("counts_on") + "GROUP BY 1, 2 ORDER BY 1, 2",
      userId, period.from, period.to);
  co_return toMonths(rows);
}

drogon::Task<CombinedTotals> StatsService::combined(int64_t userId, Period period) {
  // Each amount at its own receipt's rate. NULLIF: a receipt with a total of 0 has no rate to derive.
  const std::string counted =
      "WITH counted AS (SELECT c.receipt_id, c.side, c.counts_on, c.amount_cents * CASE WHEN r.currency = 'AUD' THEN 1 "
      "ELSE r.aud_cents::numeric / NULLIF(r.total_cents, 0) END AS amount_cents "
      "FROM v_category_amounts c JOIN v_receipt_state r ON r.id = c.receipt_id "
      "WHERE c.user_id = $1 AND" + inPeriod("c.counts_on") + ") ";
  auto rows = co_await db_->execSqlCoro(counted + "SELECT 'AUD' AS currency, " + kMonthSums +
                                            "FROM counted WHERE amount_cents IS NOT NULL GROUP BY 2 ORDER BY 2",
                                        userId, period.from, period.to);
  auto missing = co_await db_->execSqlCoro(
      counted + "SELECT count(DISTINCT receipt_id) AS n FROM counted WHERE amount_cents IS NULL", userId, period.from,
      period.to);
  co_return CombinedTotals{toMonths(rows), missing[0]["n"].as<int64_t>()};
}

drogon::Task<std::vector<CategoryTotal>> StatsService::categories(int64_t userId, Period period) {
  auto rows = co_await db_->execSqlCoro(
      "SELECT currency, side, category_id, (category_id IS NULL AND kind = 'reimbursement') AS is_reimbursement, "
      "SUM(amount_cents)::bigint AS amount FROM v_category_amounts WHERE user_id = $1 AND" +
          inPeriod("counts_on") + "GROUP BY 1, 2, 3, 4 ORDER BY 1, 2, 5 DESC, 3",
      userId, period.from, period.to);
  std::vector<CategoryTotal> totals;
  for (const auto &row : rows) {
    totals.push_back(CategoryTotal{row["currency"].as<std::string>(), row["side"].as<std::string>(),
                                   optInt(row, "category_id"), row["is_reimbursement"].as<bool>(),
                                   row["amount"].as<int64_t>()});
  }
  co_return totals;
}

drogon::Task<std::vector<MonthTotals>> StatsService::trend(int64_t userId, Period period, TrendFilter filter) {
  auto rows = co_await db_->execSqlCoro(
      "SELECT currency, to_char(counts_on, 'YYYY-MM') AS month, SUM(amount_cents)::bigint AS spend, "
      "0::bigint AS income FROM v_category_amounts c WHERE user_id = $1 AND side = 'spend' "
      "AND ($4::bigint IS NULL OR category_id = $4::bigint) AND ($5::text IS NULL OR EXISTS ("
      "SELECT 1 FROM receipts r WHERE r.id = c.receipt_id AND lower(r.merchant) = lower($5::text))) AND" +
          inPeriod("counts_on") + "GROUP BY 1, 2 ORDER BY 1, 2",
      userId, period.from, period.to, filter.categoryId, filter.merchant);
  co_return toMonths(rows);
}

drogon::Task<std::vector<PaymentMethodTotal>> StatsService::paymentMethods(int64_t userId, Period period) {
  // The base view, because a statement also lists transfers, income and prepaid purchases.
  auto rows = co_await db_->execSqlCoro(
      "SELECT currency, payment_method_id, count(*) AS num_receipts, "
      "COALESCE(SUM(total_cents) FILTER (WHERE direction = 'outflow'), 0)::bigint AS debit, "
      "COALESCE(SUM(total_cents) FILTER (WHERE direction = 'inflow'), 0)::bigint AS credit "
      "FROM v_receipt_state WHERE user_id = $1 AND is_confirmed AND" +
          inPeriod("purchase_date") + "GROUP BY 1, 2 ORDER BY 1, SUM(total_cents) DESC, 2",
      userId, period.from, period.to);
  std::vector<PaymentMethodTotal> totals;
  for (const auto &row : rows) {
    totals.push_back(PaymentMethodTotal{row["currency"].as<std::string>(), optInt(row, "payment_method_id"),
                                        row["debit"].as<int64_t>(), row["credit"].as<int64_t>(),
                                        row["num_receipts"].as<int64_t>()});
  }
  co_return totals;
}

drogon::Task<std::vector<DeductibleReceipt>> StatsService::deductibles(int64_t userId, Period period) {
  auto rows = co_await db_->execSqlCoro(
      "SELECT receipt_id, purchase_date, merchant, currency, amount_cents FROM v_tax_deductible_amounts "
      "WHERE user_id = $1 AND" + inPeriod("purchase_date") + "ORDER BY purchase_date, receipt_id",
      userId, period.from, period.to);
  std::vector<DeductibleReceipt> receipts;
  for (const auto &row : rows) {
    receipts.push_back(DeductibleReceipt{row["receipt_id"].as<int64_t>(), row["purchase_date"].as<std::string>(),
                                         optString(row, "merchant"), row["currency"].as<std::string>(),
                                         row["amount_cents"].as<int64_t>()});
  }
  co_return receipts;
}

drogon::Task<std::vector<int64_t>> StatsService::undatedReceipts(int64_t userId) {
  auto rows = co_await db_->execSqlCoro(
      "SELECT id FROM v_receipt_state WHERE user_id = $1 AND is_confirmed AND purchase_date IS NULL ORDER BY id",
      userId);
  std::vector<int64_t> ids;
  for (const auto &row : rows) {
    ids.push_back(row["id"].as<int64_t>());
  }
  co_return ids;
}

} // namespace receipt_scanner::stats
