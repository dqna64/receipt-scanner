#include "StatsController.h"

#include "controllers/Responses.h"
#include "receipts/Errors.h"
#include "receipts/JsonInput.h"
#include "stats/CsvExport.h"
#include "stats/StatsService.h"

#include <drogon/drogon.h>

#include <charconv>
#include <map>

namespace receipt_scanner {

namespace {

using http::currentUserId;
using http::jsonResponse;
using http::nullable;
using stats::CsvExport;
using stats::MonthTotals;
using stats::Parameters;
using stats::Period;
using stats::StatsService;
using Callback = StatsController::Callback;

Parameters parametersOf(const drogon::HttpRequestPtr &req) {
  return [req](const std::string &name) { return req->getParameter(name); };
}

int64_t wholeNumber(const std::string &text, const std::string &name, int64_t min, int64_t max) {
  int64_t value = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size() || value < min || value > max) {
    throw receipts::ValidationError(name + " must be a whole number from " + std::to_string(min) + " to " +
                                    std::to_string(max));
  }
  return value;
}

nlohmann::json toJson(const std::vector<MonthTotals> &months) {
  auto all = nlohmann::json::array();
  for (const auto &m : months) {
    all.push_back({{"currency", m.currency}, {"month", m.month}, {"spend_cents", m.spendCents},
                   {"income_cents", m.incomeCents}});
  }
  return all;
}

// A download, not a page: the browser saves it under `filename`.
drogon::HttpResponsePtr csvResponse(const std::string &csv, const std::string &filename) {
  auto response = drogon::HttpResponse::newHttpResponse();
  response->setContentTypeString("text/csv; charset=utf-8");
  response->addHeader("Content-Disposition", "attachment; filename=\"" + filename + "\"");
  response->setBody(csv);
  return response;
}

// "receipts-from-2026-07-01-to-2027-06-30.csv". The dates are validated, so they are safe in a header.
std::string filenameFor(const std::string &what, const Period &period) {
  return what + (period.from ? "-from-" + *period.from : "") + (period.to ? "-to-" + *period.to : "") + ".csv";
}

void sendError(const Callback &callback) { callback(http::errorResponseFor(std::current_exception())); }

} // namespace

// Also names the receipts that no period contains, so that the page can say what is missing.
drogon::Task<> StatsController::monthly(drogon::HttpRequestPtr req, Callback callback) {
  StatsService service(drogon::app().getDbClient());
  try {
    const auto period = Period::parse(parametersOf(req));
    auto months = co_await service.monthly(currentUserId(req), period);
    auto undated = co_await service.undatedReceipts(currentUserId(req));
    auto body = nlohmann::json::object();
    body["months"] = toJson(months);
    body["undated_receipt_ids"] = undated;
    callback(jsonResponse(drogon::k200OK, body));
  } catch (...) {
    sendError(callback);
  }
}

drogon::Task<> StatsController::combined(drogon::HttpRequestPtr req, Callback callback) {
  StatsService service(drogon::app().getDbClient());
  try {
    const auto period = Period::parse(parametersOf(req));
    auto totals = co_await service.combined(currentUserId(req), period);
    auto body = nlohmann::json::object();
    body["months"] = toJson(totals.months);
    body["receipts_without_rate"] = totals.receiptsWithoutRate;
    callback(jsonResponse(drogon::k200OK, body));
  } catch (...) {
    sendError(callback);
  }
}

drogon::Task<> StatsController::categories(drogon::HttpRequestPtr req, Callback callback) {
  StatsService service(drogon::app().getDbClient());
  try {
    const auto period = Period::parse(parametersOf(req));
    auto totals = co_await service.categories(currentUserId(req), period);
    auto body = nlohmann::json::array();
    for (const auto &total : totals) {
      body.push_back({{"currency", total.currency}, {"side", total.side}, {"category_id", nullable(total.categoryId)},
                      {"is_reimbursement", total.isReimbursement}, {"amount_cents", total.amountCents}});
    }
    callback(jsonResponse(drogon::k200OK, body));
  } catch (...) {
    sendError(callback);
  }
}

drogon::Task<> StatsController::trend(drogon::HttpRequestPtr req, Callback callback) {
  StatsService service(drogon::app().getDbClient());
  try {
    const auto parameter = parametersOf(req);
    const auto period = Period::parse(parameter);
    stats::TrendFilter filter;
    filter.merchant = receipts::json_input::nullableString(nlohmann::json(parameter("merchant")), "merchant");
    if (const auto id = parameter("category_id"); !id.empty()) {
      filter.categoryId = wholeNumber(id, "category_id", 1, INT64_MAX);
    }
    auto months = co_await service.trend(currentUserId(req), period, filter);
    callback(jsonResponse(drogon::k200OK, toJson(months)));
  } catch (...) {
    sendError(callback);
  }
}

drogon::Task<> StatsController::paymentMethods(drogon::HttpRequestPtr req, Callback callback) {
  StatsService service(drogon::app().getDbClient());
  try {
    const auto period = Period::parse(parametersOf(req));
    auto totals = co_await service.paymentMethods(currentUserId(req), period);
    auto body = nlohmann::json::array();
    for (const auto &total : totals) {
      body.push_back({{"currency", total.currency}, {"payment_method_id", nullable(total.paymentMethodId)},
                      {"debit_cents", total.debitCents}, {"credit_cents", total.creditCents},
                      {"num_receipts", total.numReceipts}});
    }
    callback(jsonResponse(drogon::k200OK, body));
  } catch (...) {
    sendError(callback);
  }
}

drogon::Task<> StatsController::tax(drogon::HttpRequestPtr req, Callback callback) {
  StatsService service(drogon::app().getDbClient());
  try {
    const auto period = Period::financialYear(static_cast<int>(wholeNumber(req->getParameter("fy"), "fy", 2000, 2100)));
    auto receipts = co_await service.deductibles(currentUserId(req), period);
    std::map<std::string, int64_t> totals;
    auto list = nlohmann::json::array();
    for (const auto &receipt : receipts) {
      totals[receipt.currency] += receipt.amountCents;
      list.push_back({{"id", receipt.id}, {"purchase_date", receipt.purchaseDate}, {"merchant", nullable(receipt.merchant)},
                      {"currency", receipt.currency}, {"amount_cents", receipt.amountCents}});
    }
    auto body = nlohmann::json::object();
    body["from"] = *period.from;
    body["to"] = *period.to;
    body["totals"] = totals; // currency -> cents
    body["receipts"] = std::move(list);
    callback(jsonResponse(drogon::k200OK, body));
  } catch (...) {
    sendError(callback);
  }
}

drogon::Task<> StatsController::exportReceipts(drogon::HttpRequestPtr req, Callback callback) {
  CsvExport exporter(drogon::app().getDbClient());
  try {
    const auto period = Period::parse(parametersOf(req));
    auto csv = co_await exporter.receipts(currentUserId(req), period);
    callback(csvResponse(csv, filenameFor("receipts", period)));
  } catch (...) {
    sendError(callback);
  }
}

drogon::Task<> StatsController::exportItems(drogon::HttpRequestPtr req, Callback callback) {
  CsvExport exporter(drogon::app().getDbClient());
  try {
    const auto period = Period::parse(parametersOf(req));
    auto csv = co_await exporter.items(currentUserId(req), period);
    callback(csvResponse(csv, filenameFor("items", period)));
  } catch (...) {
    sendError(callback);
  }
}

} // namespace receipt_scanner
