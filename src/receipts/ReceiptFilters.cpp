#include "ReceiptFilters.h"

#include "receipts/Errors.h"
#include "receipts/JsonInput.h"
#include "receipts/Kinds.h"
#include "receipts/ReceiptStates.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <string_view>

namespace receipt_scanner::receipts {

namespace {

constexpr std::array<std::string_view, 5> kStates{"processing", "needs_review", "scan_failed", "reviewed",
                                                  "review_queue"};

int64_t parseId(const std::string &text, const std::string &name) {
  int64_t id = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
  if (error != std::errc{} || end != text.data() + text.size() || id <= 0) {
    throw ValidationError(name + " must be a positive integer id");
  }
  return id;
}

} // namespace

ReceiptFilters ReceiptFilters::parse(const std::function<std::string(const std::string &)> &parameter) {
  ReceiptFilters filters;
  auto &values = filters.values_;
  const auto oneOf = [&](const std::string &name, const auto &isKnown) {
    if (const auto text = parameter(name); !text.empty()) {
      if (!isKnown(text)) {
        throw ValidationError("unknown " + name + ": " + text);
      }
      values[name] = text;
    }
  };
  oneOf("state", [](const auto &s) { return std::find(kStates.begin(), kStates.end(), s) != kStates.end(); });
  oneOf("kind", [](const auto &s) { return findKind(s) != nullptr; });
  oneOf("direction", [](const auto &s) { return isKnownDirection(s); });
  oneOf("source", [](const auto &s) { return std::find(source::kAll.begin(), source::kAll.end(), s) != source::kAll.end(); });
  oneOf("tax_deductible", [](const auto &s) { return s == "true" || s == "false"; });
  for (const std::string name : {"from", "to"}) {
    if (const auto text = parameter(name); !text.empty()) {
      values[name] = json_input::date(nlohmann::json(text), name);
    }
  }
  for (const std::string name : {"category_id", "tag_id", "payment_method_id"}) {
    if (const auto text = parameter(name); !text.empty()) {
      values[name] = parseId(text, name);
    }
  }
  if (const auto merchant = json_input::nullableString(nlohmann::json(parameter("merchant")), "merchant")) {
    values["merchant"] = containsPattern(*merchant);
  }
  return filters;
}

const std::string &ReceiptFilters::condition() {
  static const std::string sql = [] {
    const auto given = [](const std::string &name) { return "($2::jsonb->>'" + name + "')"; };
    const auto when = [&](const std::string &name, const std::string &test) {
      return " AND (" + given(name) + " IS NULL OR " + test + ")";
    };
    const auto onAnItem = [&](const std::string &name, const std::string &from) {
      return when(name, "EXISTS (SELECT 1 FROM " + from + " = " + given(name) + "::bigint)");
    };
    return "v_receipt_state.user_id = $1" +
           when("state", "CASE " + given("state") +
                             " WHEN 'processing' THEN scan_state IN ('uploaded', 'scanning')"
                             " WHEN 'scan_failed' THEN scan_state = 'scan_failed'"
                             " WHEN 'needs_review' THEN needs_review"
                             " WHEN 'reviewed' THEN is_confirmed"
                             " WHEN 'review_queue' THEN in_review_queue END") +
           when("from", "purchase_date >= " + given("from") + "::date") +
           when("to", "purchase_date <= " + given("to") + "::date") +
           when("merchant", "merchant ILIKE " + given("merchant") + " OR store_name_raw ILIKE " + given("merchant")) +
           when("kind", "kind = " + given("kind")) + when("direction", "direction = " + given("direction")) +
           when("source", "source = " + given("source")) +
           when("payment_method_id", "payment_method_id = " + given("payment_method_id") + "::bigint") +
           when("tax_deductible", "tax_deductible = " + given("tax_deductible") + "::boolean") +
           onAnItem("category_id", "items f WHERE f.receipt_id = v_receipt_state.id AND f.category_id") +
           onAnItem("tag_id", "items f JOIN item_tags t ON t.item_id = f.id "
                              "WHERE f.receipt_id = v_receipt_state.id AND t.tag_id");
  }();
  return sql;
}

std::string containsPattern(const std::string &text) {
  std::string pattern = "%";
  for (const char c : text) {
    if (c == '%' || c == '_' || c == '\\') {
      pattern += '\\';
    }
    pattern += c;
  }
  return pattern + "%";
}

} // namespace receipt_scanner::receipts
