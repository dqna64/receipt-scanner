#pragma once

#include "receipts/ReceiptFilters.h"

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace receipt_scanner::receipts {

// Free-text search over a user's receipts: one interface so the engine can be swapped (full text,
// an LLM that interprets the query) without touching callers.
class SearchProvider {
public:
  virtual ~SearchProvider() = default;

  // The ids of userId's receipts that match the query and the filters, best first.
  virtual drogon::Task<std::vector<int64_t>> search(int64_t userId, std::string query, ReceiptFilters filters,
                                                    int limit, int offset) = 0;
};

// The first implementation: substring matching in Postgres (ILIKE).
class PgSearchProvider : public SearchProvider {
public:
  explicit PgSearchProvider(drogon::orm::DbClientPtr db) : db_(std::move(db)) {}

  drogon::Task<std::vector<int64_t>> search(int64_t userId, std::string query, ReceiptFilters filters, int limit,
                                            int offset) override;

private:
  drogon::orm::DbClientPtr db_;
};

} // namespace receipt_scanner::receipts
