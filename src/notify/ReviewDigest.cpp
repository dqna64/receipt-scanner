#include "ReviewDigest.h"

#include <cstdint>

namespace receipt_scanner::notify {

drogon::Task<> sendDueDigests(drogon::orm::DbClientPtr db, Notifier &notifier, std::optional<std::string> now) {
  // The latest Monday 9:00 that has passed: shifted back 9 hours, it is the start of an ISO week.
  // Marked before sending, so a crash in between loses one digest rather than repeating it.
  auto due = co_await db->execSqlCoro(
      "WITH clock AS (SELECT COALESCE($1::text::timestamptz, now()) AS now), "
      "week AS (SELECT now, (date_trunc('week', (now AT TIME ZONE 'Australia/Sydney') - interval '9 hours') "
      "+ interval '9 hours') AT TIME ZONE 'Australia/Sydney' AS due_at FROM clock) "
      "UPDATE users u SET digest_checked_at = week.now FROM week WHERE u.digest_checked_at < week.due_at "
      "RETURNING u.id, (SELECT count(*) FROM v_receipt_state r WHERE r.user_id = u.id AND r.in_review_queue) AS pending",
      now);
  for (const auto &row : due) {
    const auto pending = row["pending"].as<int64_t>();
    if (pending == 0) {
      continue;
    }
    auto payload = nlohmann::json::object();
    payload["pending"] = pending;
    co_await notifier.notify(row["id"].as<int64_t>(), "review_digest", std::move(payload));
  }
}

} // namespace receipt_scanner::notify
