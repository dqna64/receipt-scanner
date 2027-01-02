#pragma once

#include <drogon/HttpController.h>
#include <drogon/utils/coroutine.h>

namespace receipt_scanner {

// The Insights page's numbers and the CSV exports. All take ?from= and ?to= (purchase dates,
// inclusive, both optional), except /stats/tax, which takes ?fy=, the year a financial year ends in.
class StatsController : public drogon::HttpController<StatsController> {
public:
  using Callback = std::function<void(const drogon::HttpResponsePtr &)>;

  METHOD_LIST_BEGIN
  ADD_METHOD_TO(StatsController::monthly, "/api/v1/stats/monthly", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(StatsController::combined, "/api/v1/stats/combined", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(StatsController::categories, "/api/v1/stats/categories", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  // ?merchant=, ?category_id=
  ADD_METHOD_TO(StatsController::trend, "/api/v1/stats/trend", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(StatsController::paymentMethods, "/api/v1/stats/payment-methods", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(StatsController::tax, "/api/v1/stats/tax", drogon::Get, "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(StatsController::exportReceipts, "/api/v1/export/receipts.csv", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(StatsController::exportItems, "/api/v1/export/items.csv", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  METHOD_LIST_END

  drogon::Task<> monthly(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> combined(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> categories(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> trend(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> paymentMethods(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> tax(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> exportReceipts(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> exportItems(drogon::HttpRequestPtr req, Callback callback);
};

} // namespace receipt_scanner
