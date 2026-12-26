#pragma once

#include "config/Env.h"

#include <drogon/orm/DbClient.h>

#include <cstddef>

namespace receipt_scanner::test {

// A client for the tests' own database, <DB_NAME>_test. The tests TRUNCATE their tables, so they
// must never connect to the database the app uses. scripts/prepare-test-db.sh creates it.
inline drogon::orm::DbClientPtr newTestDbClient(std::size_t connSize) {
  using config::envOr;
  return drogon::orm::DbClient::newPgClient(
      "host=" + envOr("DB_HOST", "127.0.0.1") + " port=" + envOr("DB_PORT", "5432") +
          " dbname=" + envOr("DB_NAME", "receipt_scanner") + "_test user=" + envOr("DB_USER", "receipt_scanner") +
          " password=" + envOr("DB_PASSWORD", ""),
      connSize);
}

} // namespace receipt_scanner::test
