// Duplicate matching and merging against real Postgres. Receipts are inserted by SQL, since what
// matters is the stored state and no image is ever read. Same GCC-safety conventions as
// ledger_test.cpp: no co_await inside a Catch2 macro.

#include "TestDb.h"
#include "auth/AuthService.h"
#include "receipts/Errors.h"
#include "receipts/MatchService.h"
#include "scan/MerchantMatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <optional>
#include <string>
#include <vector>

using receipt_scanner::receipts::ConflictError;
using receipt_scanner::receipts::MatchConfig;
using receipt_scanner::receipts::MatchService;
using receipt_scanner::receipts::ReceiptMatch;
using receipt_scanner::receipts::ReceiptNotFoundError;
using receipt_scanner::receipts::ValidationError;
using receipt_scanner::scan::PgTrgmMerchantMatcher;

namespace {

const drogon::orm::DbClientPtr &testDb() {
  static drogon::orm::DbClientPtr client = receipt_scanner::test::newTestDbClient(/*connSize=*/1);
  return client;
}

MatchService matchService() {
  static PgTrgmMerchantMatcher matcher(testDb());
  return MatchService(testDb(), matcher, MatchConfig{});
}

drogon::Task<int64_t> newUser(const std::string &email) {
  receipt_scanner::auth::AuthService auth(testDb());
  auto user = co_await auth.registerUser(email, "a-fine-password");
  co_return user.userId;
}

drogon::Task<int64_t> freshUser() {
  co_await testDb()->execSqlCoro("TRUNCATE users, receipts RESTART IDENTITY CASCADE");
  auto userId = co_await newUser("match@example.com");
  co_return userId;
}

// A purchase that a scan just proposed, unless the fields say otherwise.
struct Spec {
  std::string merchant = "Harbour Cafe";
  std::string date = "2026-12-01";
  int64_t cents = 5000;
  int images = 1;
  bool reviewed = false;
  std::string number = "";
  std::string currency = "AUD";
  std::string kind = "purchase";
};

drogon::Task<int64_t> add(int64_t userId, Spec spec) {
  const std::string direction = spec.kind == "purchase" ? "outflow" : "inflow";
  auto rows = co_await testDb()->execSqlCoro(
      "INSERT INTO receipts (user_id, merchant, purchase_date, total_cents, currency, kind, direction, source, "
      "proposed_at, reviewed_at, raw_ocr_json) VALUES ($1, $2, $3::text::date, $4, $5, $6, $7, 'scanned', "
      "now() - interval '1 minute', CASE WHEN $8::boolean THEN now() END, jsonb_build_object('from', $2::text)) "
      "RETURNING id",
      userId, spec.merchant, spec.date, spec.cents, spec.currency, spec.kind, direction, spec.reviewed);
  const auto id = rows[0]["id"].as<int64_t>();
  for (int i = 0; i < spec.images; ++i) {
    co_await testDb()->execSqlCoro("INSERT INTO receipt_images (receipt_id, user_id, image_key) VALUES ($1, $2, 'k')", id,
                                   userId);
  }
  if (!spec.number.empty()) {
    co_await testDb()->execSqlCoro("INSERT INTO receipt_identifiers (receipt_id, user_id, value) VALUES ($1, $2, $3)", id,
                                   userId, spec.number);
  }
  co_return id;
}

drogon::Task<int64_t> addItem(int64_t userId, int64_t receiptId, int64_t cents) {
  auto rows = co_await testDb()->execSqlCoro(
      "INSERT INTO items (receipt_id, user_id, name, amount_cents) VALUES ($1, $2, 'item', $3) RETURNING id", receiptId,
      userId, cents);
  co_return rows[0]["id"].as<int64_t>();
}

drogon::Task<int64_t> count(const std::string &sql, int64_t arg) {
  auto rows = co_await testDb()->execSqlCoro(sql, arg);
  co_return rows[0][0].as<int64_t>();
}

std::vector<int64_t> idsOf(const std::vector<ReceiptMatch> &matches) {
  std::vector<int64_t> ids;
  for (const auto &match : matches) {
    ids.push_back(match.receipt.id);
  }
  return ids;
}

using Ids = std::vector<int64_t>;

} // namespace

TEST_CASE("matches: a second photo of one receipt is found; another day's same-price receipt is not", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    Spec first;
    auto original = co_await add(userId, first);
    Spec misread = first;
    misread.merchant = "HARBOUR CAFE SYDNEY";
    misread.cents = 5001;
    auto again = co_await add(userId, misread);
    Spec nextWeek = first;
    nextWeek.date = "2026-12-08";
    co_await add(userId, nextWeek);
    Spec otherShop = first;
    otherShop.merchant = "Zenith Pharmacy";
    co_await add(userId, otherShop);
    Spec otherCurrency = first;
    otherCurrency.currency = "USD";
    co_await add(userId, otherCurrency);
    Spec refund = first;
    refund.kind = "refund";
    co_await add(userId, refund);
    Spec tooMuch = first;
    tooMuch.cents = 5400;
    co_await add(userId, tooMuch);

    auto found = co_await service.matches(userId, again);
    REQUIRE(idsOf(found) == Ids{original});
    CHECK(found[0].imageIds.size() == 1);
    CHECK(found[0].similarTotal);
    CHECK_FALSE(found[0].sharedIdentifier.has_value());
  }());
}

TEST_CASE("matches: a receipt without a photo is found at any date, the closest first", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    Spec pending;
    pending.images = 0;
    pending.date = "2026-11-01";
    auto lastMonth = co_await add(userId, pending);
    pending.date = "2026-12-01";
    auto thisMonth = co_await add(userId, pending);
    Spec invoice;
    invoice.date = "2026-12-09"; // 8 days after the charge was expected
    invoice.cents = 5200;
    auto uploaded = co_await add(userId, invoice);

    auto found = co_await service.matches(userId, uploaded);
    CHECK(idsOf(found) == Ids{thisMonth, lastMonth});
    // Two receipts typed in by hand are not each other's document.
    auto fromPending = co_await service.matches(userId, thisMonth);
    CHECK(fromPending.empty());
  }());
}

TEST_CASE("matches: a shared document number, and when it doesn't count", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    Spec deposit;
    deposit.number = "INV-20031";
    deposit.date = "2026-09-01";
    deposit.cents = 20000;
    auto first = co_await add(userId, deposit);
    Spec balance = deposit;
    balance.number = "inv 2oo31"; // the scanner read the zeros as letters
    balance.date = "2026-12-01";
    balance.cents = 80000;
    auto second = co_await add(userId, balance);
    Spec otherShop = deposit;
    otherShop.merchant = "Zenith Pharmacy";
    co_await add(userId, otherShop);

    auto found = co_await service.matches(userId, second);
    REQUIRE(idsOf(found) == Ids{first});
    CHECK(found[0].sharedIdentifier == "inv 2oo31");
    CHECK_FALSE(found[0].similarTotal);

    // On a third receipt from the shop, it is probably an account number.
    Spec third = deposit;
    third.date = "2026-10-01";
    third.cents = 40000;
    co_await add(userId, third);
    auto withThree = co_await service.matches(userId, second);
    CHECK(withThree.empty());

    // An order number that restarts daily counts on one day only.
    Spec order;
    order.number = "47";
    order.cents = 1000;
    auto monday = co_await add(userId, order);
    Spec split = order;
    split.cents = 9000;
    auto sameDay = co_await add(userId, split);
    auto onOneDay = co_await service.matches(userId, sameDay);
    CHECK(idsOf(onOneDay) == Ids{monday});
    co_await testDb()->execSqlCoro("UPDATE receipts SET purchase_date = '2026-12-02' WHERE id = $1", sameDay);
    auto onTwoDays = co_await service.matches(userId, sameDay);
    CHECK(onTwoDays.empty());
  }());
}

TEST_CASE("matches: different numbers rank lower, a suggested receipt first, other users' never", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    Spec spec;
    spec.number = "A-100001";
    auto differs = co_await add(userId, spec);
    spec.number = "";
    auto unnumbered = co_await add(userId, spec);
    Spec unrelated;
    unrelated.merchant = "Zenith Pharmacy";
    unrelated.cents = 99;
    auto suggested = co_await add(userId, unrelated);
    spec.number = "A-100002";
    auto uploaded = co_await add(userId, spec);
    auto strangerId = co_await newUser("stranger@example.com");
    auto strangers = co_await add(strangerId, spec);

    auto found = co_await service.matches(userId, uploaded);
    CHECK(idsOf(found) == Ids{unnumbered, differs});
    auto withSuggestion = co_await service.matches(userId, uploaded, suggested);
    REQUIRE(idsOf(withSuggestion) == Ids{suggested, unnumbered, differs});
    CHECK(withSuggestion[0].suggested);
    auto withStrangers = co_await service.matches(userId, uploaded, strangers);
    CHECK(idsOf(withStrangers) == Ids{unnumbered, differs});

    bool notFound = false;
    try {
      co_await service.matches(userId, strangers);
    } catch (const ReceiptNotFoundError &) {
      notFound = true;
    }
    CHECK(notFound);
  }());
}

TEST_CASE("merge: photos, numbers, items and references move; a reviewed target that agrees stays reviewed", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    Spec manual;
    manual.images = 0;
    manual.reviewed = true;
    auto target = co_await add(userId, manual);
    Spec upload;
    upload.images = 2;
    upload.number = "INV-1";
    auto source = co_await add(userId, upload);
    auto meal = co_await addItem(userId, source, 4900);
    auto surcharge = co_await addItem(userId, source, 100);
    co_await testDb()->execSqlCoro("INSERT INTO item_attributions (user_id, item_id, target_item_id) VALUES ($1, $2, $3)",
                                   userId, surcharge, meal);
    co_await testDb()->execSqlCoro("UPDATE receipts SET store_name_raw = 'HARBOUR 12', note = 'theirs' WHERE id = $1",
                                   source);
    co_await testDb()->execSqlCoro("UPDATE receipts SET note = 'mine' WHERE id = $1", target);
    co_await testDb()->execSqlCoro(
        "INSERT INTO recurring_transactions (user_id, name, expected_amount_cents, kind, direction, interval_n, "
        "interval_unit, anchor_date, next_expected_date, purchase_receipt_id) "
        "VALUES ($1, 'Harbour Cafe', 5000, 'purchase', 'outflow', 1, 'month', '2026-12-01', '2027-01-01', $2)",
        userId, source);

    auto merged = co_await service.mergeFrom(userId, target, source);
    CHECK(merged.id == target);
    CHECK(merged.isConfirmed);
    CHECK_FALSE(merged.scanDiff.has_value());
    CHECK(merged.storeNameRaw == "HARBOUR 12");
    CHECK(merged.note == "mine");
    CHECK(merged.identifiers.size() == 1);
    auto images = co_await count("SELECT count(*) FROM receipt_images WHERE receipt_id = $1", target);
    CHECK(images == 2);
    auto items = co_await count("SELECT count(*) FROM items WHERE receipt_id = $1", target);
    CHECK(items == 2);
    auto links = co_await count("SELECT target_item_id FROM item_attributions WHERE item_id = $1", surcharge);
    CHECK(links == meal);
    auto references = co_await count("SELECT count(*) FROM recurring_transactions WHERE purchase_receipt_id = $1", target);
    CHECK(references == 1);
    auto left = co_await count("SELECT count(*) FROM receipts WHERE id = $1", source);
    CHECK(left == 0);
  }());
}

TEST_CASE("merge: a contradiction sends the target to review with a diff; its values and items stay", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    Spec manual;
    manual.images = 0;
    manual.reviewed = true;
    auto target = co_await add(userId, manual);
    co_await addItem(userId, target, 5000);
    Spec upload;
    upload.cents = 5150;
    upload.date = "2026-12-03";
    auto source = co_await add(userId, upload);
    co_await addItem(userId, source, 5150);

    auto merged = co_await service.mergeFrom(userId, target, source);
    CHECK(merged.needsReview);
    CHECK(merged.totalCents == 5000);
    CHECK(merged.purchaseDate == "2026-12-01");
    REQUIRE(merged.scanDiff.has_value());
    CHECK((*merged.scanDiff)["total_cents"] == 5150);
    CHECK((*merged.scanDiff)["purchase_date"] == "2026-12-03");
    CHECK_FALSE(merged.scanDiff->contains("merchant"));
    REQUIRE(merged.scanDiff->contains("items")); // offered on the review screen, since the target keeps its own
    CHECK((*merged.scanDiff)["items"].size() == 1);
    CHECK((*merged.scanDiff)["items"][0]["name"] == "item");
    CHECK((*merged.scanDiff)["items"][0]["amount_cents"] == 5150);
    auto amount = co_await count("SELECT sum(amount_cents)::bigint FROM items WHERE receipt_id = $1", target);
    CHECK(amount == 5000);
  }());
}

TEST_CASE("merge: into a pending receipt, which stays pending and keeps its recurring occurrence", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    auto recurring = co_await testDb()->execSqlCoro(
        "INSERT INTO recurring_transactions (user_id, name, expected_amount_cents, kind, direction, interval_n, "
        "interval_unit, anchor_date, next_expected_date) "
        "VALUES ($1, 'Harbour Cafe', 5000, 'purchase', 'outflow', 1, 'month', '2026-12-01', '2027-01-01') RETURNING id",
        userId);
    const auto recurringId = recurring[0]["id"].as<int64_t>();
    Spec spec;
    auto target = co_await add(userId, spec);
    spec.images = 0;
    auto source = co_await add(userId, spec);
    co_await testDb()->execSqlCoro("UPDATE receipts SET recurring_id = $1, occurrence_ordinal = 3 WHERE id = $2",
                                   recurringId, source);

    auto merged = co_await service.mergeFrom(userId, target, source);
    CHECK(merged.needsReview);
    CHECK_FALSE(merged.reviewedAt.has_value());
    auto ordinal = co_await count("SELECT occurrence_ordinal::bigint FROM receipts WHERE id = $1", target);
    CHECK(ordinal == 3);
    auto linked = co_await count("SELECT recurring_id FROM receipts WHERE id = $1", target);
    CHECK(linked == recurringId);
  }());
}

TEST_CASE("merge: refused cases change nothing", "[match]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await freshUser();
    auto service = matchService();
    Spec spec;
    auto target = co_await add(userId, spec);
    auto scanning = co_await add(userId, spec);
    co_await testDb()->execSqlCoro("UPDATE receipts SET scan_state = 'uploaded' WHERE id = $1", scanning);
    Spec reviewedSpec;
    reviewedSpec.reviewed = true;
    auto reviewed = co_await add(userId, reviewedSpec);
    Spec dollars;
    dollars.currency = "USD";
    auto foreign = co_await add(userId, dollars);
    Spec refundSpec;
    refundSpec.kind = "refund";
    auto refund = co_await add(userId, refundSpec);
    auto strangerId = co_await newUser("stranger@example.com");
    auto strangers = co_await add(strangerId, spec);

    for (auto source : {target, reviewed, foreign, refund}) {
      bool refused = false;
      try {
        co_await service.mergeFrom(userId, target, source);
      } catch (const ValidationError &) {
        refused = true;
      }
      INFO("source " << source);
      CHECK(refused);
    }
    bool conflict = false;
    try {
      co_await service.mergeFrom(userId, target, scanning);
    } catch (const ConflictError &) {
      conflict = true;
    }
    CHECK(conflict);
    bool notFound = false;
    try {
      co_await service.mergeFrom(userId, target, strangers);
    } catch (const ReceiptNotFoundError &) {
      notFound = true;
    }
    CHECK(notFound);
    auto left = co_await count("SELECT count(*) FROM receipts WHERE id > $1", 0);
    CHECK(left == 6);
  }());
}
