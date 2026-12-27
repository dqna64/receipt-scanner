#include "FieldComparison.h"

#include <algorithm>

namespace receipt_scanner::scan {

drogon::Task<nlohmann::json> contradictedFields(MerchantMatcher &matcher, double merchantThreshold,
                                                ReceiptFacts recorded, ReceiptFacts found) {
  auto diff = nlohmann::json::object();
  if (found.totalCents != recorded.totalCents || found.currency != recorded.currency) {
    diff["total_cents"] = found.totalCents;
    diff["currency"] = found.currency;
  }
  if (recorded.purchaseDate && found.purchaseDate && *found.purchaseDate != *recorded.purchaseDate) {
    diff["purchase_date"] = *found.purchaseDate;
  }
  if (recorded.merchant && (found.merchant || found.storeNameRaw)) {
    double similarity = 0;
    if (found.merchant) {
      similarity = co_await matcher.similarity(*recorded.merchant, *found.merchant);
    }
    if (found.storeNameRaw && similarity < merchantThreshold) {
      auto storeSimilarity = co_await matcher.similarity(*recorded.merchant, *found.storeNameRaw);
      similarity = std::max(similarity, storeSimilarity);
    }
    if (similarity < merchantThreshold) {
      diff["merchant"] = found.merchant ? *found.merchant : *found.storeNameRaw;
    }
  }
  co_return diff;
}

} // namespace receipt_scanner::scan
