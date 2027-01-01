#pragma once

#include <drogon/HttpController.h>
#include <drogon/utils/coroutine.h>

namespace receipt_scanner {

class ReceiptController : public drogon::HttpController<ReceiptController> {
public:
  METHOD_LIST_BEGIN
  ADD_METHOD_TO(ReceiptController::upload, "/api/v1/receipts", drogon::Post,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::addImages, "/api/v1/receipts/{1}/images", drogon::Post,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::listImages, "/api/v1/receipts/{1}/images", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::list, "/api/v1/receipts", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::list, "/api/v1/search", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::merchants, "/api/v1/merchants", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::get, "/api/v1/receipts/{1}", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::remove, "/api/v1/receipts/{1}", drogon::Delete,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::image, "/api/v1/images/{1}", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  // A literal path, so Drogon matches it exactly before trying the /receipts/{1} patterns.
  ADD_METHOD_TO(ReceiptController::createManual, "/api/v1/receipts/manual", drogon::Post,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::update, "/api/v1/receipts/{1}", drogon::Patch,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::retryScan, "/api/v1/receipts/{1}/retry-scan", drogon::Post,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::matches, "/api/v1/receipts/{1}/matches", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(ReceiptController::mergeFrom, "/api/v1/receipts/{1}/merge-from", drogon::Post,
                "receipt_scanner::filters::SessionAuthFilter");
  METHOD_LIST_END

  drogon::Task<> upload(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback);
  drogon::Task<> addImages(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback,
                            int64_t id);
  drogon::Task<> listImages(drogon::HttpRequestPtr req,
                             std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id);
  drogon::Task<> list(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback);
  drogon::Task<> merchants(drogon::HttpRequestPtr req,
                            std::function<void(const drogon::HttpResponsePtr &)> callback);
  drogon::Task<> get(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback,
                      int64_t id);
  drogon::Task<> remove(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback,
                         int64_t id);
  drogon::Task<> image(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback,
                        int64_t id);
  drogon::Task<> createManual(drogon::HttpRequestPtr req,
                               std::function<void(const drogon::HttpResponsePtr &)> callback);
  drogon::Task<> update(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback,
                         int64_t id);
  drogon::Task<> retryScan(drogon::HttpRequestPtr req,
                            std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id);
  // ?suggest=<receipt id> lists that receipt first even if no match rule finds it.
  drogon::Task<> matches(drogon::HttpRequestPtr req, std::function<void(const drogon::HttpResponsePtr &)> callback,
                          int64_t id);
  // Body: {"source_id": <receipt id>}. Returns the merged receipt.
  drogon::Task<> mergeFrom(drogon::HttpRequestPtr req,
                            std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id);
};

} // namespace receipt_scanner
