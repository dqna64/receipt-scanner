#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <string>

namespace receipt_scanner::receipts {

// Filters that narrow down a list of receipts, such as kind=income. GET /receipts and GET /search both
// accept them as query parameters. A receipt is returned only if it passes every filter that is set:
//   state              processing (waiting for a scan, or in one), needs_review, scan_failed,
//                      reviewed (confirmed and current), or review_queue (needs_review, or a failed
//                      scan nobody reviewed)
//   from, to           purchase dates, inclusive; a receipt without a date matches neither
//   merchant           part of the merchant or the printed store name, in any case
//   kind, direction, source
//   category_id, tag_id   on at least one item
//   payment_method_id
//   tax_deductible     true or false
//   currency
//   counted            spend or income: the receipts behind an amount in Insights. from, to and
//                      category_id then go by what Insights counts (v_category_amounts), such as a
//                      repayment in the month and category of its purchase. category_id can also be
//                      none (uncategorized) or reimbursement (paid back, for nothing known)
class ReceiptFilters {
public:
  // No filters; parse() is the only way to set any, so the ones that are set are always valid.
  ReceiptFilters() = default;
  // `parameter(name)` returns a query parameter, or "" if it is absent. Throws ValidationError.
  static ReceiptFilters parse(const std::function<std::string(const std::string &)> &parameter);
  // The review queue is worked from its oldest receipt; every other list starts at the newest.
  bool isOldestFirst() const { return values_.value("state", "") == "review_queue"; }
  // A condition on v_receipt_state that expects the user id as $1 and json() as $2.
  static const std::string &condition();
  std::string json() const { return values_.dump(); }

private:
  nlohmann::json values_ = nlohmann::json::object(); // only the filters given
};

// `text` as an ILIKE pattern that matches it anywhere, with its own % and _ taken literally.
std::string containsPattern(const std::string &text);

} // namespace receipt_scanner::receipts
