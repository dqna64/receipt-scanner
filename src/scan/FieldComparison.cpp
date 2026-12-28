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

void addFoundItems(nlohmann::json &diff, const std::vector<receipts::ItemInput> &items) {
  if (!diff.contains("total_cents") || items.empty()) {
    return;
  }
  auto found = nlohmann::json::array();
  for (const auto &item : items) {
    auto entry = nlohmann::json::object();
    entry["name"] = item.name ? nlohmann::json(*item.name) : nlohmann::json(nullptr);
    entry["quantity"] = item.quantity ? nlohmann::json(*item.quantity) : nlohmann::json(nullptr);
    entry["amount_cents"] = item.amountCents;
    entry["category_id"] = item.categoryId ? nlohmann::json(*item.categoryId) : nlohmann::json(nullptr);
    entry["tag_ids"] = item.tagIds;
    found.push_back(std::move(entry));
  }
  diff["items"] = std::move(found);
}

} // namespace receipt_scanner::scan
