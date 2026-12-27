#pragma once

#include "scan/MerchantMatcher.h"

#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>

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

} // namespace receipt_scanner::scan
