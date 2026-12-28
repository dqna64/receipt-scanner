#include "RecurringController.h"

#include "controllers/Responses.h"
#include "receipts/RecurringService.h"

#include <drogon/drogon.h>

namespace receipt_scanner {

namespace {

using http::currentUserId;
using http::jsonResponse;
using http::nullable;
using receipts::Recurring;
using receipts::RecurringService;

nlohmann::json toJson(const Recurring &r) {
  return nlohmann::json{
      {"id", r.id},
      {"name", r.name},
      {"merchant", nullable(r.merchant)},
      {"kind", r.kind},
      {"direction", r.direction},
      {"expected_amount_cents", r.expectedAmountCents},
      {"currency", r.currency},
      {"interval_n", r.intervalN},
      {"interval_unit", r.intervalUnit},
      {"anchor_date", r.anchorDate},
      {"occurrences_generated", r.occurrencesGenerated},
      {"next_expected_date", r.finished ? nlohmann::json(nullptr) : nlohmann::json(r.nextExpectedDate)},
      {"end_date", nullable(r.endDate)},
      {"occurrences_total", nullable(r.occurrencesTotal)},
      {"purchase_receipt_id", nullable(r.purchaseReceiptId)},
      {"default_payment_method_id", nullable(r.defaultPaymentMethodId)},
      {"default_category_id", nullable(r.defaultCategoryId)},
      {"default_tax_deductible", r.defaultTaxDeductible},
      {"active", r.active},
      {"finished", r.finished},
      {"has_receipts", r.hasReceipts},
  };
}

} // namespace

drogon::Task<> RecurringController::list(drogon::HttpRequestPtr req, Callback callback) {
  RecurringService service(drogon::app().getDbClient());
  try {
    auto all = co_await service.list(currentUserId(req));
    nlohmann::json arr = nlohmann::json::array();
    for (const auto &recurring : all) {
      arr.push_back(toJson(recurring));
    }
    callback(jsonResponse(drogon::k200OK, arr));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

drogon::Task<> RecurringController::create(drogon::HttpRequestPtr req, Callback callback) {
  auto body = http::parseBody(req);
  RecurringService service(drogon::app().getDbClient());
  try {
    auto recurring = co_await service.create(currentUserId(req), body);
    callback(jsonResponse(drogon::k201Created, toJson(recurring)));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

drogon::Task<> RecurringController::update(drogon::HttpRequestPtr req, Callback callback, int64_t id) {
  auto body = http::parseBody(req);
  RecurringService service(drogon::app().getDbClient());
  try {
    auto recurring = co_await service.update(currentUserId(req), id, body);
    callback(jsonResponse(drogon::k200OK, toJson(recurring)));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

drogon::Task<> RecurringController::remove(drogon::HttpRequestPtr req, Callback callback, int64_t id) {
  RecurringService service(drogon::app().getDbClient());
  try {
    co_await service.remove(currentUserId(req), id);
    callback(jsonResponse(drogon::k200OK, {{"status", "ok"}}));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

} // namespace receipt_scanner
