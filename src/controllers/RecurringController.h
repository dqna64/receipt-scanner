#pragma once

#include <drogon/HttpController.h>
#include <drogon/utils/coroutine.h>

namespace receipt_scanner {

// Recurring definitions: list / create / update / delete, backed by RecurringService. The receipts
// they generate are ordinary ones in the review queue.
class RecurringController : public drogon::HttpController<RecurringController> {
public:
  using Callback = std::function<void(const drogon::HttpResponsePtr &)>;

  METHOD_LIST_BEGIN
  ADD_METHOD_TO(RecurringController::list, "/api/v1/recurring", drogon::Get,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(RecurringController::create, "/api/v1/recurring", drogon::Post,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(RecurringController::update, "/api/v1/recurring/{1}", drogon::Patch,
                "receipt_scanner::filters::SessionAuthFilter");
  ADD_METHOD_TO(RecurringController::remove, "/api/v1/recurring/{1}", drogon::Delete,
                "receipt_scanner::filters::SessionAuthFilter");
  METHOD_LIST_END

  drogon::Task<> list(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> create(drogon::HttpRequestPtr req, Callback callback);
  drogon::Task<> update(drogon::HttpRequestPtr req, Callback callback, int64_t id);
  drogon::Task<> remove(drogon::HttpRequestPtr req, Callback callback, int64_t id);
};

} // namespace receipt_scanner
