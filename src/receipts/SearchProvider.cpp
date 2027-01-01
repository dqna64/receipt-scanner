#include "SearchProvider.h"

#include <sstream>

namespace receipt_scanner::receipts {

// This implementation splits the query at spaces and keeps the receipts where ILIKE finds each word
// somewhere in the merchant, the printed store name, the note or an item's name. It doesn't score
// matches, so "best first" here is just newest first. A query without words keeps every receipt.
drogon::Task<std::vector<int64_t>> PgSearchProvider::search(int64_t userId, std::string query, ReceiptFilters filters,
                                                            int limit, int offset) {
  auto patterns = nlohmann::json::array();
  std::istringstream words(query);
  for (std::string word; words >> word;) {
    patterns.push_back(containsPattern(word));
  }
  auto rows = co_await db_->execSqlCoro(
      "SELECT id FROM v_receipt_state WHERE " + ReceiptFilters::condition() +
          " AND NOT EXISTS (SELECT 1 FROM jsonb_array_elements_text($3::jsonb) AS w(pattern) WHERE NOT ("
          "COALESCE(merchant ILIKE w.pattern, false) OR COALESCE(store_name_raw ILIKE w.pattern, false) "
          "OR COALESCE(note ILIKE w.pattern, false) "
          "OR EXISTS (SELECT 1 FROM items s WHERE s.receipt_id = v_receipt_state.id AND s.name ILIKE w.pattern))) "
          "ORDER BY created_at DESC, id DESC LIMIT $4::int OFFSET $5::int",
      userId, filters.json(), patterns.dump(), limit, offset);
  std::vector<int64_t> ids;
  for (const auto &row : rows) {
    ids.push_back(row["id"].as<int64_t>());
  }
  co_return ids;
}

} // namespace receipt_scanner::receipts
