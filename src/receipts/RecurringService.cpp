#include "RecurringService.h"

#include "receipts/ItemService.h"
#include "receipts/JsonInput.h"
#include "receipts/Kinds.h"
#include "receipts/ReceiptStates.h"
#include "receipts/RecurrenceSchedule.h"
#include "receipts/RowValues.h"

#include <trantor/utils/Logger.h>

#include <algorithm>

namespace receipt_scanner::receipts {

namespace {

namespace in = json_input;
using namespace row_values;

constexpr int64_t kMaxInterval = 1000;
constexpr int64_t kMaxOccurrences = 10000;

const std::string kColumns =
    "id, name, merchant, kind, direction, expected_amount_cents, currency, interval_n::bigint AS interval_n, "
    "interval_unit, anchor_date::text AS anchor_date, occurrences_generated::bigint AS occurrences_generated, "
    "next_expected_date::text AS next_expected_date, end_date::text AS end_date, "
    "occurrences_total::bigint AS occurrences_total, purchase_receipt_id, default_payment_method_id, "
    "default_category_id, default_tax_deductible, active, "
    "EXISTS (SELECT 1 FROM receipts WHERE recurring_id = recurring_transactions.id) AS has_receipts";

RecurrenceSchedule scheduleOf(const Recurring &r) {
  RecurrenceSchedule schedule{parseDate(r.anchorDate), r.intervalN, r.intervalUnit};
  if (r.endDate) {
    schedule.endDate = parseDate(*r.endDate);
  }
  schedule.total = r.occurrencesTotal;
  return schedule;
}

Recurring rowToRecurring(const drogon::orm::Row &row) {
  Recurring r;
  r.id = row["id"].as<int64_t>();
  r.name = row["name"].as<std::string>();
  r.merchant = optString(row, "merchant");
  r.kind = row["kind"].as<std::string>();
  r.direction = row["direction"].as<std::string>();
  r.expectedAmountCents = row["expected_amount_cents"].as<int64_t>();
  r.currency = row["currency"].as<std::string>();
  r.intervalN = row["interval_n"].as<int64_t>();
  r.intervalUnit = row["interval_unit"].as<std::string>();
  r.anchorDate = row["anchor_date"].as<std::string>();
  r.occurrencesGenerated = row["occurrences_generated"].as<int64_t>();
  r.nextExpectedDate = row["next_expected_date"].as<std::string>();
  r.endDate = optString(row, "end_date");
  r.occurrencesTotal = optInt(row, "occurrences_total");
  r.purchaseReceiptId = optInt(row, "purchase_receipt_id");
  r.defaultPaymentMethodId = optInt(row, "default_payment_method_id");
  r.defaultCategoryId = optInt(row, "default_category_id");
  r.defaultTaxDeductible = row["default_tax_deductible"].as<bool>();
  r.active = row["active"].as<bool>();
  r.hasReceipts = row["has_receipts"].as<bool>();
  r.finished = scheduleOf(r).endsAfter(r.occurrencesGenerated);
  return r;
}

int64_t positiveInt(const nlohmann::json &value, std::string_view field, int64_t max) {
  if (!value.is_number_integer() || value.get<int64_t>() < 1 || value.get<int64_t>() > max) {
    throw ValidationError(std::string(field) + " must be a whole number from 1 to " + std::to_string(max));
  }
  return value.get<int64_t>();
}

// The keys present in `body` over `r`; a null clears a nullable field. A kind given without a
// direction takes the kind's own one.
void applyFields(Recurring &r, const nlohmann::json &body) {
  in::setIfPresent(body, "name", r.name, in::requiredString);
  in::setIfPresent(body, "merchant", r.merchant, in::nullableString);
  in::setIfPresent(body, "kind", r.kind, in::requiredString);
  in::setIfPresent(body, "direction", r.direction, in::requiredString);
  in::setIfPresent(body, "expected_amount_cents", r.expectedAmountCents, in::cents);
  in::setIfPresent(body, "currency", r.currency, in::currency);
  in::setIfPresent(body, "interval_n", r.intervalN,
                   [](const auto &value, auto field) { return positiveInt(value, field, kMaxInterval); });
  in::setIfPresent(body, "interval_unit", r.intervalUnit, in::requiredString);
  in::setIfPresent(body, "anchor_date", r.anchorDate, in::date);
  in::setIfPresent(body, "end_date", r.endDate, in::nullableDate);
  in::setIfPresent(body, "occurrences_total", r.occurrencesTotal,
                   [](const auto &value, auto field) -> std::optional<int64_t> {
                     return value.is_null() ? std::nullopt : std::optional(positiveInt(value, field, kMaxOccurrences));
                   });
  in::setIfPresent(body, "purchase_receipt_id", r.purchaseReceiptId, in::nullableId);
  in::setIfPresent(body, "default_payment_method_id", r.defaultPaymentMethodId, in::nullableId);
  in::setIfPresent(body, "default_category_id", r.defaultCategoryId, in::nullableId);
  in::setIfPresent(body, "default_tax_deductible", r.defaultTaxDeductible, in::boolean);

  const auto *rules = findKind(r.kind);
  if (rules && rules->canonicalDirection && !body.contains("direction")) {
    r.direction = *rules->canonicalDirection;
  }
}

// The rules that need no database.
void validate(const Recurring &r) {
  if (r.kind != "purchase" && r.kind != "transfer" && r.kind != "income") {
    throw ValidationError("kind must be one of: purchase, transfer, income");
  }
  const auto &rules = rulesFor(r.kind);
  if (!isKnownDirection(r.direction)) {
    throw ValidationError("direction must be inflow or outflow");
  }
  if (rules.canonicalDirection && r.direction != *rules.canonicalDirection) {
    throw ValidationError("a " + r.kind + " is always an " + std::string(*rules.canonicalDirection));
  }
  if (r.defaultTaxDeductible && !rules.allowsTaxDeductible) {
    throw ValidationError("a " + r.kind + " can't be tax deductible");
  }
  if (std::find(kIntervalUnits.begin(), kIntervalUnits.end(), r.intervalUnit) == kIntervalUnits.end()) {
    throw ValidationError("interval_unit must be one of: day, week, month, year");
  }
  if (r.endDate && *r.endDate < r.anchorDate) {
    throw ValidationError("end_date is before the first date");
  }
}

drogon::Task<> validateReferences(const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t userId,
                                  const Recurring &r) {
  if (r.defaultCategoryId) {
    co_await ItemService::requireCategoryFitsKind(transaction, userId, *r.defaultCategoryId, r.kind);
  }
  if (r.defaultPaymentMethodId) {
    auto found = co_await transaction->execSqlCoro("SELECT 1 FROM payment_methods WHERE id = $1 AND user_id = $2",
                                                   *r.defaultPaymentMethodId, userId);
    if (found.empty()) {
      throw ValidationError("default_payment_method_id does not exist");
    }
  }
  if (r.purchaseReceiptId) {
    auto found = co_await transaction->execSqlCoro("SELECT 1 FROM receipts WHERE id = $1 AND user_id = $2",
                                                   *r.purchaseReceiptId, userId);
    if (found.empty()) {
      throw ValidationError("purchase_receipt_id does not exist");
    }
  }
}

} // namespace

drogon::Task<std::string> RecurringService::today() {
  if (today_) {
    co_return *today_;
  }
  auto rows = co_await db_->execSqlCoro("SELECT (now() AT TIME ZONE 'Australia/Sydney')::date::text AS today");
  co_return rows[0]["today"].as<std::string>();
}

drogon::Task<std::vector<Recurring>> RecurringService::list(int64_t userId) {
  auto rows = co_await db_->execSqlCoro("SELECT " + kColumns + " FROM recurring_transactions WHERE user_id = $1 "
                                        "ORDER BY active DESC, next_expected_date, id",
                                        userId);
  std::vector<Recurring> all;
  for (const auto &row : rows) {
    all.push_back(rowToRecurring(row));
  }
  co_return all;
}

drogon::Task<Recurring> RecurringService::create(int64_t userId, const nlohmann::json &body) {
  in::requireObject(body);
  in::rejectUnknownKeys(body, {"name", "merchant", "kind", "direction", "expected_amount_cents", "currency",
                               "interval_n", "interval_unit", "anchor_date", "end_date", "occurrences_total",
                               "purchase_receipt_id", "default_payment_method_id", "default_category_id",
                               "default_tax_deductible"});
  for (const auto *key : {"name", "expected_amount_cents", "interval_unit", "anchor_date"}) {
    if (!body.contains(key)) {
      throw ValidationError(std::string(key) + " is required");
    }
  }
  if (body.contains("kind") && body["kind"] == "transfer" && !body.contains("direction")) {
    throw ValidationError("direction is required for a transfer");
  }
  Recurring r;
  applyFields(r, body);
  validate(r);

  const auto day = co_await today();
  auto transaction = co_await db_->newTransactionCoro();
  try { // rollback on every non-success exit -- Drogon's Transaction commits in its destructor
    co_await validateReferences(transaction, userId, r);
    auto rows = co_await transaction->execSqlCoro(
        "INSERT INTO recurring_transactions (user_id, name, merchant, kind, direction, expected_amount_cents, currency, "
        "interval_n, interval_unit, anchor_date, next_expected_date, end_date, occurrences_total, purchase_receipt_id, "
        "default_payment_method_id, default_category_id, default_tax_deductible) "
        "VALUES ($1, $2, $3, $4, $5, $6, $7, $8::bigint, $9, $10::text::date, $10::text::date, $11::text::date, "
        "$12::bigint, $13, $14, $15, $16) RETURNING id",
        userId, r.name, r.merchant, r.kind, r.direction, r.expectedAmountCents, r.currency, r.intervalN, r.intervalUnit,
        r.anchorDate, r.endDate, r.occurrencesTotal, r.purchaseReceiptId, r.defaultPaymentMethodId, r.defaultCategoryId,
        r.defaultTaxDeductible);
    const auto id = rows[0]["id"].as<int64_t>();
    co_await generateFor(transaction, id, day);
    auto created =
        co_await transaction->execSqlCoro("SELECT " + kColumns + " FROM recurring_transactions WHERE id = $1", id);
    co_return rowToRecurring(created[0]);
  } catch (...) {
    transaction->rollback();
    throw;
  }
}

drogon::Task<Recurring> RecurringService::update(int64_t userId, int64_t id, const nlohmann::json &body) {
  in::requireObject(body);
  in::rejectUnknownKeys(body, {"name", "merchant", "kind", "direction", "expected_amount_cents", "currency",
                               "interval_n", "interval_unit", "anchor_date", "end_date", "occurrences_total",
                               "purchase_receipt_id", "default_payment_method_id", "default_category_id",
                               "default_tax_deductible", "active"});
  const auto day = co_await today();
  std::optional<Recurring> updated;
  auto transaction = co_await db_->newTransactionCoro();
  try { // rollback on every non-success exit -- see create
    auto rows = co_await transaction->execSqlCoro(
        "SELECT " + kColumns + " FROM recurring_transactions WHERE id = $1 AND user_id = $2 FOR UPDATE", id, userId);
    if (rows.empty()) {
      throw NotFoundError("recurring transaction not found");
    }
    const auto before = rowToRecurring(rows[0]);
    auto r = before;
    applyFields(r, body);
    in::setIfPresent(body, "active", r.active, in::boolean);
    validate(r);
    const bool rescheduled =
        r.anchorDate != before.anchorDate || r.intervalN != before.intervalN || r.intervalUnit != before.intervalUnit;
    if (rescheduled && before.hasReceipts) {
      throw ValidationError("the first date and the interval can't change while receipts from this schedule exist -- "
                            "delete those receipts first, or pause this and add a new one");
    }
    if (rescheduled) {
      r.occurrencesGenerated = 0;
    }
    co_await validateReferences(transaction, userId, r);

    const auto schedule = scheduleOf(r);
    const bool resuming = r.active && !before.active;
    if (resuming) {
      // Everything due before today is skipped; one due today still gets its receipt.
      r.occurrencesGenerated =
          std::max(r.occurrencesGenerated, schedule.countBy(parseDate(day) - std::chrono::days{1}));
    }
    r.finished = schedule.endsAfter(r.occurrencesGenerated);
    if (r.finished && resuming) {
      throw ValidationError("this has no payments left -- change its end date or number of payments first");
    }
    if (rescheduled && before.finished && !body.contains("active")) {
      r.active = true; // it had stopped by itself, not been paused
    }
    r.active = r.active && !r.finished;
    r.nextExpectedDate = formatDate(schedule.dateOf(r.occurrencesGenerated + 1));
    co_await transaction->execSqlCoro(
        "UPDATE recurring_transactions SET name = $1, merchant = $2, kind = $3, direction = $4, "
        "expected_amount_cents = $5, currency = $6, interval_n = $7::bigint, interval_unit = $8, "
        "anchor_date = $9::text::date, occurrences_generated = $10::bigint, next_expected_date = $11::text::date, "
        "end_date = $12::text::date, occurrences_total = $13::bigint, purchase_receipt_id = $14, "
        "default_payment_method_id = $15, default_category_id = $16, default_tax_deductible = $17, active = $18 "
        "WHERE id = $19",
        r.name, r.merchant, r.kind, r.direction, r.expectedAmountCents, r.currency, r.intervalN, r.intervalUnit,
        r.anchorDate, r.occurrencesGenerated, r.nextExpectedDate, r.endDate, r.occurrencesTotal, r.purchaseReceiptId,
        r.defaultPaymentMethodId, r.defaultCategoryId, r.defaultTaxDeductible, r.active, id);
    if (rescheduled) {
      co_await generateFor(transaction, id, day);
    }
    auto saved =
        co_await transaction->execSqlCoro("SELECT " + kColumns + " FROM recurring_transactions WHERE id = $1", id);
    updated = rowToRecurring(saved[0]);
  } catch (...) {
    transaction->rollback();
    throw;
  }
  co_return *updated;
}

drogon::Task<> RecurringService::remove(int64_t userId, int64_t id) {
  auto rows = co_await db_->execSqlCoro(
      "DELETE FROM recurring_transactions WHERE id = $1 AND user_id = $2 RETURNING id", id, userId);
  if (rows.empty()) {
    throw NotFoundError("recurring transaction not found");
  }
}

drogon::Task<int> RecurringService::generateDue() {
  const auto day = co_await today();
  auto due = co_await db_->execSqlCoro(
      "SELECT id FROM recurring_transactions WHERE active AND next_expected_date <= $1::text::date "
      "ORDER BY next_expected_date, id",
      day);
  int created = 0;
  for (const auto &row : due) {
    const auto id = row["id"].as<int64_t>();
    auto transaction = co_await db_->newTransactionCoro();
    try { // rollback on every non-success exit -- see create
      const bool generated = co_await generateFor(transaction, id, day);
      created += generated ? 1 : 0;
    } catch (const std::exception &e) {
      transaction->rollback();
      LOG_ERROR << "recurring transaction " << id << ": " << e.what();
    }
  }
  co_return created;
}

drogon::Task<bool> RecurringService::generateFor(const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t id,
                                                 std::string today) {
  // Checked again under the lock: another call may have handled it since it was listed.
  auto rows = co_await transaction->execSqlCoro(
      "SELECT user_id, " + kColumns + " FROM recurring_transactions "
      "WHERE id = $1 AND active AND next_expected_date <= $2::text::date FOR UPDATE SKIP LOCKED",
      id, today);
  if (rows.empty()) {
    co_return false;
  }
  const auto userId = rows[0]["user_id"].as<int64_t>();
  const auto r = rowToRecurring(rows[0]);
  const auto schedule = scheduleOf(r);
  const auto ordinal = schedule.countBy(parseDate(today));
  const bool isNew = ordinal > r.occurrencesGenerated;
  if (isNew) {
    const auto merchant = r.merchant.value_or(r.name);
    const auto date = formatDate(schedule.dateOf(ordinal));
    auto inserted = co_await transaction->execSqlCoro(
        "INSERT INTO receipts (user_id, kind, direction, total_cents, currency, merchant, purchase_date, "
        "payment_method_id, tax_deductible, source, scan_state, proposed_at, recurring_id, occurrence_ordinal) "
        "VALUES ($1, $2, $3, $4, $5, $6, $7::text::date, $8, $9, $10, $11, now(), $12, $13::bigint) RETURNING id",
        userId, r.kind, r.direction, r.expectedAmountCents, r.currency, merchant, date, r.defaultPaymentMethodId,
        r.defaultTaxDeductible, std::string(source::kRecurring), std::string(scan_state::kIdle), id, ordinal);
    ItemInput item;
    item.name = merchant;
    item.amountCents = r.expectedAmountCents;
    item.categoryId = r.defaultCategoryId;
    co_await ItemService::insert(transaction, userId, inserted[0]["id"].as<int64_t>(), r.kind, item);
  }
  const auto done = std::max(ordinal, r.occurrencesGenerated);
  const auto next = formatDate(schedule.dateOf(done + 1));
  const bool active = !schedule.endsAfter(done);
  co_await transaction->execSqlCoro(
      "UPDATE recurring_transactions SET occurrences_generated = $1::bigint, next_expected_date = $2::text::date, "
      "active = $3 WHERE id = $4",
      done, next, active, id);
  co_return isNew;
}

} // namespace receipt_scanner::receipts
