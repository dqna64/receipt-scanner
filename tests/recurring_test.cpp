// Recurring transactions and the weekly digest against real Postgres, with a fixed "today". Same
// GCC-safety conventions as ledger_test.cpp: no co_await inside a Catch2 macro.

#include "TestDb.h"
#include "auth/AuthService.h"
#include "notify/ReviewDigest.h"
#include "receipts/MatchService.h"
#include "receipts/RecurrenceSchedule.h"
#include "receipts/RecurringService.h"
#include "receipts/ReferenceDataService.h"
#include "scan/MerchantMatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <string>
#include <vector>

using namespace receipt_scanner::receipts;

namespace {

// One connection, so that each query waits for the commit before it.
const drogon::orm::DbClientPtr &testDb() {
  static drogon::orm::DbClientPtr client = receipt_scanner::test::newTestDbClient(/*connSize=*/1);
  return client;
}

RecurringService on(const std::string &today) { return RecurringService(testDb(), today); }

drogon::Task<int64_t> newUser(const std::string &email) {
  receipt_scanner::auth::AuthService auth(testDb());
  auto user = co_await auth.registerUser(email, "a-fine-password");
  co_return user.userId;
}

drogon::Task<int64_t> freshUser() {
  co_await testDb()->execSqlCoro("TRUNCATE users, receipts RESTART IDENTITY CASCADE");
  auto userId = co_await newUser("recurring@example.com");
  co_return userId;
}

nlohmann::json definition(const std::string &first, int intervalN, const std::string &unit) {
  auto body = nlohmann::json::object();
  body["name"] = "Phone plan";
  body["expected_amount_cents"] = 3000;
  body["anchor_date"] = first;
  body["interval_n"] = intervalN;
  body["interval_unit"] = unit;
  return body;
}

// "date#ordinal" of every generated receipt, in order.
drogon::Task<std::string> generated() {
  auto rows = co_await testDb()->execSqlCoro(
      "SELECT COALESCE(string_agg(purchase_date::text || '#' || occurrence_ordinal, ' ' ORDER BY id), '') "
      "FROM receipts WHERE source = 'recurring'");
  co_return rows[0][0].as<std::string>();
}

template <typename Error, typename Call> drogon::Task<bool> fails(Call call) {
  bool failed = false;
  try {
    co_await call();
  } catch (const Error &) {
    failed = true;
  }
  co_return failed;
}

RecurrenceSchedule schedule(const std::string &first, int64_t n, const std::string &unit) {
  return RecurrenceSchedule{parseDate(first), n, unit};
}

std::string dates(const RecurrenceSchedule &s, int count) {
  std::string all;
  for (int i = 1; i <= count; ++i) {
    all += (i > 1 ? " " : "") + formatDate(s.dateOf(i));
  }
  return all;
}

} // namespace

TEST_CASE("schedule: month ends clamp without drifting", "[recurring]") {
  CHECK(dates(schedule("2027-01-31", 1, "month"), 4) == "2027-01-31 2027-02-28 2027-03-31 2027-04-30");
  CHECK(dates(schedule("2028-01-31", 1, "month"), 2) == "2028-01-31 2028-02-29");
  CHECK(dates(schedule("2028-02-29", 1, "year"), 5) == "2028-02-29 2029-02-28 2030-02-28 2031-02-28 2032-02-29");
  CHECK(dates(schedule("2026-11-30", 3, "month"), 3) == "2026-11-30 2027-02-28 2027-05-30");
  CHECK(dates(schedule("2026-12-25", 2, "week"), 3) == "2026-12-25 2027-01-08 2027-01-22");
  CHECK(dates(schedule("2026-12-30", 10, "day"), 2) == "2026-12-30 2027-01-09");
}

TEST_CASE("schedule: countBy is the number of dates up to a day, for every unit", "[recurring]") {
  for (const auto &unit : kIntervalUnits) {
    for (int n : {1, 2, 5}) {
      const auto s = schedule("2027-01-31", n, std::string(unit));
      int64_t expected = 0;
      for (auto day = parseDate("2027-01-29"); day < parseDate("2030-03-05"); day += std::chrono::days{1}) {
        while (s.dateOf(expected + 1) <= day) {
          ++expected;
        }
        INFO(unit << " x" << n << " on " << formatDate(day));
        REQUIRE(s.countBy(day) == expected);
      }
    }
  }
  auto finite = schedule("2027-01-01", 1, "month");
  finite.total = 4;
  CHECK(finite.countBy(parseDate("2028-01-01")) == 4);
  CHECK_FALSE(finite.endsAfter(3));
  CHECK(finite.endsAfter(4));
  finite.total.reset();
  finite.endDate = parseDate("2027-02-28");
  CHECK(finite.countBy(parseDate("2028-01-01")) == 2);
  CHECK(finite.endsAfter(2));
}

TEST_CASE("recurring: interval units agree with the DB's CHECK constraint", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto rows = co_await testDb()->execSqlCoro(
        "SELECT pg_get_constraintdef(oid) FROM pg_constraint WHERE conname = 'recurring_transactions_interval_unit_check'");
    REQUIRE(rows.size() == 1);
    const auto check = rows[0][0].as<std::string>();
    size_t quoted = 0;
    for (const auto &unit : kIntervalUnits) {
      CHECK(check.find("'" + std::string(unit) + "'") != std::string::npos);
      quoted += 2;
    }
    CHECK(static_cast<size_t>(std::count(check.begin(), check.end(), '\'')) == quoted);
  }());
}

TEST_CASE("recurring: a due occurrence becomes one pending receipt with the defaults", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    CategoryService categories(testDb());
    auto categoryBody = nlohmann::json::object();
    categoryBody["name"] = "phone";
    auto category = co_await categories.create(userId, categoryBody);
    auto body = definition("2027-01-10", 1, "month");
    body["default_category_id"] = category.id;
    body["default_tax_deductible"] = true;
    auto early = on("2027-01-09");
    auto created = co_await early.create(userId, body);
    CHECK(created.nextExpectedDate == "2027-01-10");
    auto none = co_await early.generateDue();
    CHECK(none == 0);

    auto dueDay = on("2027-01-10");
    auto alsoDueDay = on("2027-01-10");
    auto first = co_await dueDay.generateDue();
    auto again = co_await alsoDueDay.generateDue();
    CHECK(first == 1);
    CHECK(again == 0);
    auto rows = co_await testDb()->execSqlCoro(
        "SELECT r.merchant, r.total_cents, r.tax_deductible, r.needs_review, r.is_confirmed, i.category_id, "
        "i.amount_cents FROM v_receipt_state r JOIN items i ON i.receipt_id = r.id");
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["merchant"].as<std::string>() == "Phone plan");
    CHECK(rows[0]["total_cents"].as<int64_t>() == 3000);
    CHECK(rows[0]["tax_deductible"].as<bool>());
    CHECK(rows[0]["needs_review"].as<bool>());
    CHECK_FALSE(rows[0]["is_confirmed"].as<bool>());
    CHECK(rows[0]["category_id"].as<int64_t>() == category.id);
    CHECK(rows[0]["amount_cents"].as<int64_t>() == 3000);
    auto list = co_await dueDay.list(userId);
    REQUIRE(list.size() == 1);
    CHECK(list[0].nextExpectedDate == "2027-02-10");

    // The category can't move to the income side while a definition would put it on purchases.
    auto flip = nlohmann::json::object();
    flip["is_income"] = true;
    co_await testDb()->execSqlCoro("DELETE FROM receipts");
    bool refused = false;
    try {
      co_await categories.update(userId, category.id, flip);
    } catch (const ValidationError &) {
      refused = true;
    }
    CHECK(refused);
  }());
}

TEST_CASE("recurring: overlapping ticks create one receipt", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto before = on("2027-01-01");
    auto body = definition("2027-01-10", 1, "month");
    co_await before.create(userId, body);
    auto none = co_await generated(); // waits for the commit
    CHECK(none.empty());
    static auto twoConnections = receipt_scanner::test::newTestDbClient(/*connSize=*/2);
    RecurringService a(twoConnections, "2027-01-10");
    RecurringService b(twoConnections, "2027-01-10");
    std::vector<drogon::Task<int>> ticks;
    ticks.push_back(a.generateDue());
    ticks.push_back(b.generateDue());
    auto counts = co_await drogon::when_all(std::move(ticks));
    CHECK(counts[0] + counts[1] == 1);
    auto receipts = co_await twoConnections->execSqlCoro("SELECT count(*) AS n FROM receipts");
    CHECK(receipts[0]["n"].as<int64_t>() <= 1); // the commit may still be on its way
  }());
}

TEST_CASE("recurring: after downtime only the latest missed occurrence appears, and a finite plan still ends",
          "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto body = definition("2027-01-01", 2, "week"); // 1 Jan, 15 Jan, 29 Jan, 12 Feb
    body["occurrences_total"] = 4;
    auto start = on("2027-01-01");
    auto plan = co_await start.create(userId, body);
    CHECK(plan.occurrencesGenerated == 1);

    auto afterGap = on("2027-02-01");
    co_await afterGap.generateDue();
    auto receipts = co_await generated();
    CHECK(receipts == "2027-01-01#1 2027-01-29#3");
    auto last = on("2027-02-12");
    co_await last.generateDue();
    auto later = on("2027-06-01");
    co_await later.generateDue();
    receipts = co_await generated();
    CHECK(receipts == "2027-01-01#1 2027-01-29#3 2027-02-12#4");
    auto list = co_await later.list(userId);
    CHECK_FALSE(list[0].active);
    CHECK(list[0].finished);
  }());
}

TEST_CASE("recurring: an end date stops it; adding one that started long ago gives only its latest", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto body = definition("2024-03-31", 1, "month");
    body["end_date"] = "2027-02-28";
    auto january = on("2027-01-15");
    auto created = co_await january.create(userId, body);
    CHECK(created.nextExpectedDate == "2027-01-31");
    CHECK(created.occurrencesGenerated == 34);
    auto may = on("2027-05-01");
    co_await may.generateDue();
    auto receipts = co_await generated();
    CHECK(receipts == "2026-12-31#34 2027-02-28#36");
    auto list = co_await may.list(userId);
    CHECK_FALSE(list[0].active);
  }());
}

TEST_CASE("recurring: pausing skips what comes due, and resuming goes on from today", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto january = on("2027-01-10");
    auto body = definition("2027-01-10", 1, "month");
    auto plan = co_await january.create(userId, body);
    auto pause = nlohmann::json::object();
    pause["active"] = false;
    co_await january.update(userId, plan.id, pause);
    auto april = on("2027-04-10");
    co_await april.generateDue();
    auto receipts = co_await generated();
    CHECK(receipts == "2027-01-10#1");
    auto resume = nlohmann::json::object();
    resume["active"] = true;
    auto resumed = co_await april.update(userId, plan.id, resume);
    CHECK(resumed.nextExpectedDate == "2027-04-10");
    co_await april.generateDue();
    receipts = co_await generated();
    CHECK(receipts == "2027-01-10#1 2027-04-10#4");
  }());
}

TEST_CASE("recurring: edits, refused edits, and tenant isolation", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = on("2027-01-10");
    auto body = definition("2027-01-20", 1, "month");
    auto plan = co_await service.create(userId, body);

    auto move = nlohmann::json::object();
    move["anchor_date"] = "2027-01-15";
    auto moved = co_await service.update(userId, plan.id, move);
    CHECK(moved.nextExpectedDate == "2027-01-15");
    auto later = on("2027-01-15");
    co_await later.generateDue();
    move["anchor_date"] = "2027-01-16";
    auto locked = co_await fails<ValidationError>([&] { return later.update(userId, plan.id, move); });
    CHECK(locked);
    auto price = nlohmann::json::object();
    price["expected_amount_cents"] = 3500;
    auto dearer = co_await later.update(userId, plan.id, price);
    CHECK(dearer.expectedAmountCents == 3500);
    auto shorten = nlohmann::json::object();
    shorten["occurrences_total"] = 1;
    auto ended = co_await later.update(userId, plan.id, shorten);
    CHECK(ended.finished);
    CHECK_FALSE(ended.active);
    auto resume = nlohmann::json::object();
    resume["active"] = true;
    auto nothingLeft = co_await fails<ValidationError>([&] { return later.update(userId, plan.id, resume); });
    CHECK(nothingLeft);

    const std::vector<std::pair<std::string, nlohmann::json>> bad{
        {"kind", "refund"},          {"kind", "transfer"},     {"interval_n", 0},
        {"interval_unit", "decade"}, {"occurrences_total", 0}, {"end_date", "2026-01-01"},
        {"default_category_id", 999999}, {"default_payment_method_id", 999999}, {"purchase_receipt_id", 999999}};
    for (const auto &[key, value] : bad) {
      auto wrong = body;
      wrong[key] = value;
      auto refused = co_await fails<ValidationError>([&] { return service.create(userId, wrong); });
      INFO(key << " = " << value.dump());
      CHECK(refused);
    }

    auto strangerId = co_await newUser("stranger@example.com");
    auto hidden = co_await fails<NotFoundError>([&] { return service.update(strangerId, plan.id, price); });
    CHECK(hidden);
    bool notRemoved = false;
    try {
      co_await service.remove(strangerId, plan.id);
    } catch (const NotFoundError &) {
      notRemoved = true;
    }
    CHECK(notRemoved);
    auto theirs = co_await service.list(strangerId);
    CHECK(theirs.empty());
    co_await service.remove(userId, plan.id);
    auto receipts = co_await testDb()->execSqlCoro("SELECT recurring_id FROM receipts");
    REQUIRE(receipts.size() == 1); // the receipt outlives its definition
    CHECK(receipts[0]["recurring_id"].isNull());
  }());
}

TEST_CASE("recurring: deleting its receipts frees the schedule, and changing it restarts the count", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = on("2027-01-20");
    auto body = definition("2027-01-05", 1, "month");
    body["occurrences_total"] = 1;
    auto plan = co_await service.create(userId, body);
    CHECK(plan.finished);
    CHECK(plan.hasReceipts);

    auto change = nlohmann::json::object();
    change["anchor_date"] = "2027-01-15";
    auto locked = co_await fails<ValidationError>([&] { return service.update(userId, plan.id, change); });
    CHECK(locked);

    co_await testDb()->execSqlCoro("DELETE FROM receipts WHERE recurring_id = $1", plan.id);
    auto price = nlohmann::json::object();
    price["expected_amount_cents"] = 3500;
    auto dearer = co_await service.update(userId, plan.id, price);
    CHECK_FALSE(dearer.hasReceipts);
    CHECK(dearer.occurrencesGenerated == 1); // the deleted payment isn't created again
    auto none = co_await generated();
    CHECK(none.empty());

    auto moved = co_await service.update(userId, plan.id, change);
    CHECK(moved.finished);
    CHECK(moved.hasReceipts);
    auto again = co_await generated();
    CHECK(again == "2027-01-15#1");

    co_await testDb()->execSqlCoro("DELETE FROM receipts WHERE recurring_id = $1", plan.id);
    change["anchor_date"] = "2027-02-01";
    auto future = co_await service.update(userId, plan.id, change);
    CHECK(future.active);
    CHECK(future.occurrencesGenerated == 0);
    CHECK(future.nextExpectedDate == "2027-02-01");

    auto pause = nlohmann::json::object();
    pause["active"] = false;
    co_await service.update(userId, plan.id, pause);
    change["anchor_date"] = "2027-01-10";
    auto paused = co_await service.update(userId, plan.id, change);
    CHECK_FALSE(paused.active);
    CHECK_FALSE(paused.hasReceipts);
  }());
}

TEST_CASE("recurring: an uploaded invoice is offered the pending receipt, whose values win the merge", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    receipt_scanner::scan::PgTrgmMerchantMatcher matcher(testDb());
    auto userId = co_await freshUser();
    auto service = on("2027-01-10");
    co_await service.create(userId, definition("2027-01-10", 1, "month"));
    auto pendingRows = co_await testDb()->execSqlCoro("SELECT id FROM receipts");
    const auto pending = pendingRows[0]["id"].as<int64_t>();
    auto uploadRows = co_await testDb()->execSqlCoro(
        "INSERT INTO receipts (user_id, merchant, purchase_date, total_cents, kind, direction, source, proposed_at) "
        "VALUES ($1, 'Phone plan', '2027-01-18', 3120, 'purchase', 'outflow', 'scanned', now()) RETURNING id",
        userId);
    const auto upload = uploadRows[0]["id"].as<int64_t>();
    co_await testDb()->execSqlCoro("INSERT INTO receipt_images (receipt_id, user_id, image_key) VALUES ($1, $2, 'k')",
                                   upload, userId);

    MatchService matches(testDb(), matcher, MatchConfig{});
    auto found = co_await matches.matches(userId, upload);
    REQUIRE(found.size() == 1);
    CHECK(found[0].receipt.id == pending);
    auto merged = co_await matches.mergeFrom(userId, pending, upload);
    CHECK(merged.needsReview);
    CHECK(merged.totalCents == 3000);
    CHECK(merged.purchaseDate == "2027-01-10");
    REQUIRE(merged.scanDiff.has_value());
    CHECK((*merged.scanDiff)["total_cents"] == 3120);
    CHECK((*merged.scanDiff)["purchase_date"] == "2027-01-18");
  }());
}

namespace {

class CountingNotifier : public receipt_scanner::notify::Notifier {
public:
  drogon::Task<> notify(int64_t userId, std::string event, nlohmann::json payload) override {
    sent.push_back(std::to_string(userId) + " " + event + " " + payload.dump());
    co_return;
  }
  std::vector<std::string> sent;
};

} // namespace

TEST_CASE("digest: once a week from Monday 9:00 in Sydney, and only to users with something to review", "[recurring]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    using receipt_scanner::notify::sendDueDigests;
    auto busy = co_await freshUser();
    co_await newUser("idle@example.com");
    co_await testDb()->execSqlCoro("UPDATE users SET digest_checked_at = '2027-01-06 12:00+11'"); // a Wednesday
    co_await testDb()->execSqlCoro(
        "INSERT INTO receipts (user_id, kind, direction, source, proposed_at) "
        "SELECT $1::bigint, 'purchase', 'outflow', 'scanned', now() FROM generate_series(1, 2)",
        busy);
    CountingNotifier notifier;
    const std::string beforeNine = "2027-01-11 08:59+11";
    const std::string atNine = "2027-01-11 09:00+11";
    const std::string sunday = "2027-01-17 23:00+11";
    const std::string lateNextWeek = "2027-01-20 15:00+11";
    co_await sendDueDigests(testDb(), notifier, beforeNine);
    CHECK(notifier.sent.empty());
    co_await sendDueDigests(testDb(), notifier, atNine);
    co_await sendDueDigests(testDb(), notifier, atNine);
    co_await sendDueDigests(testDb(), notifier, sunday);
    REQUIRE(notifier.sent.size() == 1);
    CHECK(notifier.sent[0] == std::to_string(busy) + " review_digest {\"pending\":2}");
    co_await sendDueDigests(testDb(), notifier, lateNextWeek);
    CHECK(notifier.sent.size() == 2);
  }());
}
