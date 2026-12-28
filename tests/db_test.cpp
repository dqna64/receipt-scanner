#include "TestDb.h"
#include "db/InTransaction.h"

#include <catch2/catch_test_macros.hpp>
#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

namespace {

// A shared, process-lifetime client rather than one per TEST_CASE: destroying a DbClientPtr
// tends to join its own I/O thread from within one of that thread's own callbacks when it's
// torn down mid-test-run, which deadlocks. One client for the whole test binary sidesteps it.
const drogon::orm::DbClientPtr &testClient() {
  static drogon::orm::DbClientPtr client = receipt_scanner::test::newTestDbClient(/*connSize=*/1);
  return client;
}

} // namespace

TEST_CASE("coroutine DB round-trip", "[db]") {
  const auto &db = testClient();

  drogon::sync_wait([&]() -> drogon::Task<> {
    auto result = co_await db->execSqlCoro("SELECT 1 AS one");
    REQUIRE(result.size() == 1);
    REQUIRE(result[0]["one"].as<int>() == 1);
  }());
}

// Exercises the Invariants truth table (spec) through the actual views: income never leaks into
// spend, and its items reach the income item view.
TEST_CASE("Invariants: income excluded from spend, included in the income views", "[db][invariants]") {
  const auto &db = testClient();

  drogon::sync_wait([&]() -> drogon::Task<> {
    co_await db->execSqlCoro("TRUNCATE users, categories, receipts, items RESTART IDENTITY CASCADE");

    auto userResult =
        co_await db->execSqlCoro("INSERT INTO users (email, password_hash) VALUES ($1, $2) RETURNING id",
                                  "invariants-test@example.com", "hash");
    auto userId = userResult[0]["id"].as<int64_t>();

    auto catResult = co_await db->execSqlCoro(
        "INSERT INTO categories (user_id, name, is_income) VALUES ($1, $2, true) RETURNING id", userId, "salary");
    auto categoryId = catResult[0]["id"].as<int64_t>();

    auto receiptResult = co_await db->execSqlCoro(
        "INSERT INTO receipts (user_id, merchant, purchase_date, total_cents, direction, kind, source, reviewed_at) "
        "VALUES ($1, 'Employer', '2026-09-01', 300000, 'inflow', 'income', 'manual', now()) RETURNING id",
        userId);
    auto receiptId = receiptResult[0]["id"].as<int64_t>();

    co_await db->execSqlCoro(
        "INSERT INTO items (receipt_id, user_id, name, amount_cents, category_id) "
        "VALUES ($1, $2, 'net pay', 300000, $3)",
        receiptId, userId, categoryId);

    auto spendCheck = co_await db->execSqlCoro("SELECT COUNT(*) AS n FROM v_countable_spend WHERE id = $1", receiptId);
    REQUIRE(spendCheck[0]["n"].as<int64_t>() == 0);

    auto incomeCheck = co_await db->execSqlCoro("SELECT COUNT(*) AS n FROM v_income WHERE id = $1", receiptId);
    REQUIRE(incomeCheck[0]["n"].as<int64_t>() == 1);

    auto itemSumCheck = co_await db->execSqlCoro(
        "SELECT COALESCE(SUM(amount_cents), 0) AS total FROM v_income_items WHERE receipt_id = $1", receiptId);
    REQUIRE(itemSumCheck[0]["total"].as<int64_t>() == 300000);

    co_await db->execSqlCoro("TRUNCATE users, categories, receipts, items RESTART IDENTITY CASCADE");
  }());
}

// The table is temporary, so one connection throughout. Its deferred foreign key is only checked by the commit.
TEST_CASE("inTransaction: returns once committed, rolls back on a throw, and reports a commit that fails", "[db]") {
  namespace db = receipt_scanner::db;
  const auto &client = testClient();

  drogon::sync_wait([&]() -> drogon::Task<> {
    co_await client->execSqlCoro("CREATE TEMP TABLE commit_test (id INT PRIMARY KEY, "
                                 "parent INT REFERENCES commit_test DEFERRABLE INITIALLY DEFERRED)");
    const auto insert = [](const db::TransactionPtr &transaction, int id, int parent) -> drogon::Task<int> {
      co_await transaction->execSqlCoro("INSERT INTO commit_test VALUES ($1, $2)", id, parent);
      co_return id;
    };
    const auto outcome = [&](auto work) -> drogon::Task<std::string> {
      std::string error = "committed";
      try {
        co_await db::inTransaction(client, work);
      } catch (const std::exception &e) {
        error = e.what();
      }
      auto rows = co_await client->execSqlCoro("SELECT count(*) AS n FROM commit_test");
      const auto count = rows[0]["n"].template as<std::string>();
      co_return error + ", rows " + count;
    };

    const auto good = [&](const db::TransactionPtr &transaction) { return insert(transaction, 1, 1); };
    auto returned = co_await db::inTransaction(client, good);
    CHECK(returned == 1);

    const auto throws = [&](const db::TransactionPtr &transaction) -> drogon::Task<> {
      co_await insert(transaction, 2, 1);
      throw std::runtime_error("changed my mind");
    };
    auto thrown = co_await outcome(throws);
    CHECK(thrown == "changed my mind, rows 1");

    const auto orphan = [&](const db::TransactionPtr &transaction) { return insert(transaction, 3, 99); };
    auto refused = co_await outcome(orphan);
    CHECK(refused == "the database did not commit the transaction, rows 1");

    const auto swallows = [&](const db::TransactionPtr &transaction) -> drogon::Task<> {
      co_await insert(transaction, 4, 1);
      try {
        co_await insert(transaction, 4, 1);
      } catch (const std::exception &) {
      }
    };
    auto swallowed = co_await outcome(swallows);
    CHECK(swallowed == "the database did not commit the transaction, rows 1");

    co_await client->execSqlCoro("DROP TABLE commit_test");
  }());
}

TEST_CASE("inTransaction: another connection sees the change at once, and a lost connection is an error", "[db]") {
  namespace db = receipt_scanner::db;
  static const auto two = receipt_scanner::test::newTestDbClient(/*connSize=*/2);
  const auto &other = testClient();

  drogon::sync_wait([&]() -> drogon::Task<> {
    co_await other->execSqlCoro("DROP TABLE IF EXISTS commit_seen");
    co_await other->execSqlCoro("CREATE TABLE commit_seen (id INT)");
    int missed = 0;
    for (int i = 1; i <= 200; ++i) {
      co_await db::inTransaction(two, [&](const db::TransactionPtr &transaction) -> drogon::Task<> {
        co_await transaction->execSqlCoro("INSERT INTO commit_seen VALUES ($1)", i);
      });
      auto seen = co_await other->execSqlCoro("SELECT count(*) AS n FROM commit_seen");
      missed += seen[0]["n"].as<int>() == i ? 0 : 1;
    }
    CHECK(missed == 0);

    bool failed = false;
    try {
      co_await db::inTransaction(two, [&](const db::TransactionPtr &transaction) -> drogon::Task<> {
        auto pid = co_await transaction->execSqlCoro("SELECT pg_backend_pid() AS pid");
        co_await transaction->execSqlCoro("INSERT INTO commit_seen VALUES (0)");
        co_await other->execSqlCoro("SELECT pg_terminate_backend($1::int)", pid[0]["pid"].as<int>());
      });
    } catch (const std::exception &) {
      failed = true;
    }
    CHECK(failed);
    auto rows = co_await other->execSqlCoro("SELECT count(*) AS n FROM commit_seen WHERE id = 0");
    CHECK(rows[0]["n"].as<int>() == 0);
    co_await other->execSqlCoro("DROP TABLE commit_seen");
  }());
}
