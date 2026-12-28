#pragma once

#include "receipts/LedgerInput.h"
#include "scan/MerchantMatcher.h"

#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Compares two descriptions of a transaction. Shared by verify scans (the record vs the photo) and
// by merging one receipt into another (the kept one vs the one merged in).
namespace receipt_scanner::scan {

struct ReceiptFacts {
  int64_t totalCents;
  std::string currency;
  std::optional<std::string> merchant;
  std::optional<std::string> storeNameRaw;
  std::optional<std::string> purchaseDate;
};

// The found value of each recorded field that `found` contradicts, keyed like the receipt JSON
// (total_cents with currency, purchase_date, merchant); empty if nothing does. Total and date are
// exact, the merchant fuzzy: it agrees if either found name reaches merchantThreshold, since a long
// raw store name can dilute the similarity. A field that either side lacks is not compared.
drogon::Task<nlohmann::json> contradictedFields(MerchantMatcher &matcher, double merchantThreshold,
                                                ReceiptFacts recorded, ReceiptFacts found);

// Adds the found items to a diff whose total is contradicted, as "items": taking the found total
// usually means taking their amounts too. Does nothing if the total agrees.
void addFoundItems(nlohmann::json &diff, const std::vector<receipts::ItemInput> &items);

} // namespace receipt_scanner::scan
