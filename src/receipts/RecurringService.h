#pragma once

#include "receipts/Errors.h"

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace receipt_scanner::receipts {

// A definition of something that repeats: a subscription, an instalment plan, a salary.
struct Recurring {
  int64_t id = 0;
  std::string name;
  std::optional<std::string> merchant; // nullopt: the generated receipts use the name
  std::string kind = "purchase";       // purchase, transfer or income
  std::string direction = "outflow";
  int64_t expectedAmountCents = 0;
  std::string currency = "AUD";
  int64_t intervalN = 1;
  std::string intervalUnit; // kIntervalUnits
  std::string anchorDate;   // the first occurrence's date
  int64_t occurrencesGenerated = 0; // the ordinal of the latest occurrence that has come due
  std::string nextExpectedDate;     // means nothing once finished
  std::optional<std::string> endDate;
  std::optional<int64_t> occurrencesTotal;
  std::optional<int64_t> purchaseReceiptId; // what an instalment plan pays off
  std::optional<int64_t> defaultPaymentMethodId;
  std::optional<int64_t> defaultCategoryId;
  bool defaultTaxDeductible = false;
  bool active = true;    // false: paused, or finished
  bool finished = false; // derived: past its end date or its number of occurrences
  bool hasReceipts = false; // derived: a receipt of it exists, which fixes the first date and interval
};

// Recurring definitions, and the pending receipts they turn into (spec Recurring). When an
// occurrence comes due, a receipt that needs review is created from the definition, with one item in
// the default category; the user confirms it, or deletes it if the charge didn't happen.
//
// Dates are calendar days in Australia/Sydney. `today` ("YYYY-MM-DD") replaces the real one in tests.
class RecurringService {
public:
  explicit RecurringService(drogon::orm::DbClientPtr db, std::optional<std::string> today = std::nullopt)
      : db_(std::move(db)), today_(std::move(today)) {}

  // All of userId's definitions: active ones first, by next date.
  drogon::Task<std::vector<Recurring>> list(int64_t userId);
  // Body: name, expected_amount_cents, interval_unit and anchor_date are required; also merchant,
  // kind, direction (required for a transfer), currency, interval_n, end_date, occurrences_total,
  // purchase_receipt_id, default_payment_method_id, default_category_id, default_tax_deductible.
  // If occurrences are already due, the latest one gets its receipt at once. Throws ValidationError.
  drogon::Task<Recurring> create(int64_t userId, const nlohmann::json &body);
  // Partial; also "active", to pause and resume. Occurrences that came due during a pause are
  // skipped, but still count towards occurrences_total. The first date and the interval can't change
  // while a receipt of it exists, since its receipts are numbered from them. Once those are deleted,
  // changing either starts the count again, and the latest occurrence already due gets its receipt.
  // Throws NotFoundError, ValidationError.
  drogon::Task<Recurring> update(int64_t userId, int64_t id, const nlohmann::json &body);
  // The receipts it created stay. Throws NotFoundError.
  drogon::Task<> remove(int64_t userId, int64_t id);

  // Creates the receipts that are due, for all users, and returns how many. If several occurrences
  // of one definition came due since the last call (the server was down), only the latest gets a
  // receipt, but all are counted, so that a finite plan still ends on time. Safe to run twice at
  // once. One definition that fails is logged and doesn't stop the others.
  drogon::Task<int> generateDue();

private:
  drogon::Task<std::string> today();
  // Whether a receipt was created: not if the definition isn't due, or another call has it.
  static drogon::Task<bool> generateFor(const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t id,
                                        std::string today);

  drogon::orm::DbClientPtr db_;
  std::optional<std::string> today_;
};

} // namespace receipt_scanner::receipts
