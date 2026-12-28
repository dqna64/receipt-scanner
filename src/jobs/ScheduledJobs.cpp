#include "ScheduledJobs.h"

#include "config/Env.h"
#include "notify/ReviewDigest.h"
#include "receipts/RecurringService.h"

#include <drogon/drogon.h>

#include <exception>
#include <string>

namespace receipt_scanner::jobs {

namespace {

drogon::Task<> tick() {
  try {
    receipts::RecurringService recurring(drogon::app().getDbClient());
    const int created = co_await recurring.generateDue();
    if (created > 0) {
      LOG_INFO << "recurring: created " << created << " receipts";
    }
  } catch (const std::exception &e) {
    LOG_ERROR << "recurring: " << e.what();
  }
  try {
    co_await notify::sendDueDigests(drogon::app().getDbClient(), notify::notifier());
  } catch (const std::exception &e) {
    LOG_ERROR << "weekly digest: " << e.what();
  }
}

} // namespace

void startScheduledJobs() {
  const double tickSeconds = std::stod(config::envOr("SCHEDULE_TICK_SECONDS", "60"));
  drogon::async_run(tick);
  drogon::app().getLoop()->runEvery(tickSeconds, [] { drogon::async_run(tick); });
}

} // namespace receipt_scanner::jobs
