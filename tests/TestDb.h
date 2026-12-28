#pragma once

#include "config/Env.h"

#include <drogon/orm/DbClient.h>

#include <cstddef>

namespace receipt_scanner::test {

// A client for the tests' own database, <DB_NAME>_test. The tests TRUNCATE their tables, so they
// must never connect to the database the app uses. scripts/prepare-test-db.sh creates it.
//
// The client is never destroyed. Its own thread holds it briefly after each query, so if the
// process exited just then, that thread would destroy it, join itself and abort.
inline drogon::orm::DbClientPtr newTestDbClient(std::size_t connSize) {
  using config::envOr;
  const auto *kept = new drogon::orm::DbClientPtr(drogon::orm::DbClient::newPgClient(
      "host=" + envOr("DB_HOST", "127.0.0.1") + " port=" + envOr("DB_PORT", "5432") +
          " dbname=" + envOr("DB_NAME", "receipt_scanner") + "_test user=" + envOr("DB_USER", "receipt_scanner") +
          " password=" + envOr("DB_PASSWORD", ""),
      connSize));
  return *kept;
}

} // namespace receipt_scanner::test
