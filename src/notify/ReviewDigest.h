#pragma once

#include "notify/Notifier.h"

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <optional>
#include <string>

namespace receipt_scanner::notify {

// Sends each user's weekly digest if it is due: "review_digest" with {"pending": the number of
// receipts in their review queue}, or nothing if the queue is empty. It is due from 9:00 on Monday,
// Sydney time. Call it often: users.digest_checked_at makes it once a week for each user, across
// restarts and concurrent calls, and a digest that was due while the server was down goes out late.
// `now` (a timestamptz literal) replaces the current time in tests.
drogon::Task<> sendDueDigests(drogon::orm::DbClientPtr db, Notifier &notifier,
                              std::optional<std::string> now = std::nullopt);

} // namespace receipt_scanner::notify
