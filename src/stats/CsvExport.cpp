#include "CsvExport.h"

#include "receipts/RowValues.h"

#include <cstdlib>
#include <string_view>

namespace receipt_scanner::stats {

namespace {

using receipts::row_values::optString;

// Excel reads a CSV as UTF-8 only if it starts with this mark.
constexpr std::string_view kUtf8Mark = "\xEF\xBB\xBF";

// Unlike the insights, an export without limits includes the receipts that have no date.
const std::string kInPeriod =
    " ($2::text IS NULL OR r.purchase_date >= $2::text::date) AND ($3::text IS NULL OR r.purchase_date <= $3::text::date) ";

std::string text(const drogon::orm::Row &row, const std::string &field) {
  return csvText(optString(row, field).value_or(""));
}

std::string plain(const drogon::orm::Row &row, const std::string &field) { return optString(row, field).value_or(""); }

// Cents as "-1234.50".
std::string amount(const drogon::orm::Row &row, const std::string &field) {
  if (row[field].isNull()) {
    return "";
  }
  const auto cents = row[field].as<int64_t>();
  const auto magnitude = std::llabs(cents);
  const auto rest = std::to_string(magnitude % 100);
  return (cents < 0 ? "-" : "") + std::to_string(magnitude / 100) + "." + (rest.size() < 2 ? "0" : "") + rest;
}

} // namespace

std::string csvLine(const std::vector<std::string> &fields) {
  std::string line;
  for (size_t i = 0; i < fields.size(); ++i) {
    const auto &field = fields[i];
    line += i == 0 ? "" : ",";
    if (field.find_first_of(",\"\r\n") == std::string::npos) {
      line += field;
      continue;
    }
    line += '"';
    for (const char c : field) {
      line += c == '"' ? std::string("\"\"") : std::string(1, c);
    }
    line += '"';
  }
  return line + "\r\n";
}

std::string csvText(const std::string &text) {
  return !text.empty() && std::string_view("=+-@\t\r").find(text[0]) != std::string_view::npos ? "'" + text : text;
}

drogon::Task<std::string> CsvExport::receipts(int64_t userId, Period period) {
  auto rows = co_await db_->execSqlCoro(
      "SELECT r.id::text AS id, r.purchase_date, r.kind, r.direction, r.merchant, r.store_name_raw, r.currency, "
      "r.total_cents, r.aud_cents, pm.name AS payment_method, r.tax_deductible, tax.amount_cents AS tax_cents, r.note, "
      "r.source, "
      "(SELECT string_agg(value, '; ' ORDER BY value) FROM receipt_identifiers i WHERE i.receipt_id = r.id) AS numbers "
      "FROM v_receipt_state r LEFT JOIN payment_methods pm ON pm.id = r.payment_method_id "
      "LEFT JOIN v_tax_deductible_amounts tax ON tax.receipt_id = r.id AND tax.user_id = r.user_id "
      "WHERE r.user_id = $1 AND r.is_confirmed AND" + kInPeriod + "ORDER BY r.purchase_date, r.id",
      userId, period.from, period.to);
  const std::vector<std::string> header{"receipt_id", "date", "kind", "direction", "merchant", "printed_store_name",
                                        "currency", "total", "total_in_aud", "payment_method", "tax_deductible",
                                        "tax_deductible_amount", "document_numbers", "note", "source"};
  std::string csv = std::string(kUtf8Mark) + csvLine(header);
  for (const auto &row : rows) {
    const std::vector<std::string> fields{
        plain(row, "id"), plain(row, "purchase_date"), plain(row, "kind"), plain(row, "direction"),
        text(row, "merchant"), text(row, "store_name_raw"), plain(row, "currency"), amount(row, "total_cents"),
        amount(row, "aud_cents"), text(row, "payment_method"), row["tax_deductible"].as<bool>() ? "yes" : "no",
        amount(row, "tax_cents"), text(row, "numbers"), text(row, "note"), plain(row, "source")};
    csv += csvLine(fields);
  }
  co_return csv;
}

drogon::Task<std::string> CsvExport::items(int64_t userId, Period period) {
  auto rows = co_await db_->execSqlCoro(
      "SELECT i.id::text AS id, r.id::text AS receipt_id, r.purchase_date, r.merchant, r.kind, r.currency, i.name, "
      "i.quantity::text AS quantity, i.amount_cents, c.name AS category, r.tax_deductible, "
      "(SELECT string_agg(t.name, '; ' ORDER BY t.name) FROM item_tags it JOIN tags t ON t.id = it.tag_id "
      "WHERE it.item_id = i.id) AS tags, "
      "(SELECT string_agg(t.id || ' ' || t.name, '; ' ORDER BY t.id) FROM item_attributions a "
      "JOIN items t ON t.id = a.target_item_id WHERE a.item_id = i.id) AS linked_to "
      "FROM items i JOIN v_receipt_state r ON r.id = i.receipt_id LEFT JOIN categories c ON c.id = i.category_id "
      "WHERE r.user_id = $1 AND r.is_confirmed AND" + kInPeriod + "ORDER BY r.purchase_date, r.id, i.id",
      userId, period.from, period.to);
  const std::vector<std::string> header{"item_id", "receipt_id", "date", "merchant", "kind", "currency", "item",
                                        "quantity", "amount", "category", "tags", "tax_deductible",
                                        "linked_to_items"};
  std::string csv = std::string(kUtf8Mark) + csvLine(header);
  for (const auto &row : rows) {
    const std::vector<std::string> fields{
        plain(row, "id"), plain(row, "receipt_id"), plain(row, "purchase_date"), text(row, "merchant"),
        plain(row, "kind"), plain(row, "currency"), text(row, "name"), plain(row, "quantity"),
        amount(row, "amount_cents"), text(row, "category"), text(row, "tags"),
        row["tax_deductible"].as<bool>() ? "yes" : "no", text(row, "linked_to")};
    csv += csvLine(fields);
  }
  co_return csv;
}

} // namespace receipt_scanner::stats
