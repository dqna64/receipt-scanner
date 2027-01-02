// The receipt list's filters, free-text search, and the merchants quick-add offers.

#include "TestDb.h"
#include "auth/AuthService.h"
#include "receipts/AppServices.h"
#include "receipts/ReceiptService.h"
#include "receipts/SearchProvider.h"
#include "storage/ImageStore.h"

#include <catch2/catch_test_macros.hpp>
#include <drogon/utils/coroutine.h>

#include <map>
#include <string>

using namespace receipt_scanner::receipts;

namespace {

const drogon::orm::DbClientPtr &testDb() {
  static drogon::orm::DbClientPtr client = receipt_scanner::test::newTestDbClient(/*connSize=*/1);
  return client;
}

// Nothing here touches images.
class NoImages : public receipt_scanner::storage::ImageStore {
public:
  drogon::Task<> put(std::string, std::string, std::string) override { throw std::logic_error("put"); }
  drogon::Task<std::string> get(std::string) override { throw std::logic_error("get"); }
  drogon::Task<> remove(std::string) override { throw std::logic_error("remove"); }
};

ReceiptService service() {
  static NoImages images;
  return ReceiptService(testDb(), images, imageNormalizer());
}

ReceiptFilters filters(const std::map<std::string, std::string> &given) {
  return ReceiptFilters::parse([&](const std::string &name) {
    const auto it = given.find(name);
    return it == given.end() ? std::string() : it->second;
  });
}

drogon::Task<int64_t> newUser(const std::string &email) {
  receipt_scanner::auth::AuthService auth(testDb());
  auto user = co_await auth.registerUser(email, "a-fine-password");
  co_return user.userId;
}

drogon::Task<int64_t> one(const std::string &sql, int64_t arg) {
  auto rows = co_await testDb()->execSqlCoro(sql, arg);
  co_return rows[0][0].as<int64_t>();
}

// Five receipts whose merchants are also their names below. Returns the user.
drogon::Task<int64_t> seed() {
  co_await testDb()->execSqlCoro("TRUNCATE users, receipts RESTART IDENTITY CASCADE");
  auto userId = co_await newUser("browse@example.com");
  co_await testDb()->execSqlCoro(
      "INSERT INTO receipts (user_id, merchant, store_name_raw, note, purchase_date, total_cents, kind, direction, "
      "source, scan_state, tax_deductible, proposed_at, reviewed_at, payment_method_id, created_at) "
      "SELECT $1, v.merchant, v.raw, v.note, v.day::date, 500, v.kind, v.direction, v.source, v.scan_state, v.tax, "
      "CASE WHEN v.proposed THEN now() END, CASE WHEN v.reviewed THEN now() END, "
      "CASE WHEN v.cash THEN (SELECT id FROM payment_methods WHERE user_id = $1 AND name = 'cash') END, "
      "now() + v.n * interval '1 second' FROM (VALUES "
      "(1, 'cafe', 'HARBOUR 100% CAFE', 'with Sam', '2026-11-01', 'purchase', 'outflow', 'manual', 'idle', false, false, true, true), "
      "(2, 'chemist', NULL, NULL, '2026-11-15', 'purchase', 'outflow', 'scanned', 'idle', true, true, false, false), "
      "(3, 'employer', NULL, NULL, '2026-12-01', 'income', 'inflow', 'recurring', 'idle', false, true, true, false), "
      "(4, 'failed', NULL, NULL, NULL, 'purchase', 'outflow', 'scanned', 'scan_failed', false, false, false, false), "
      "(5, 'waiting', NULL, NULL, NULL, 'purchase', 'outflow', 'scanned', 'uploaded', false, false, false, false)) "
      "AS v(n, merchant, raw, note, day, kind, direction, source, scan_state, tax, proposed, reviewed, cash)",
      userId);
  co_await testDb()->execSqlCoro(
      "INSERT INTO items (receipt_id, user_id, name, amount_cents, category_id) SELECT r.id, $1, v.name, 250, "
      "CASE WHEN v.categorized THEN (SELECT min(id) FROM categories WHERE user_id = $1 AND NOT is_income) END "
      "FROM receipts r JOIN (VALUES ('cafe', 'Flat White', true), ('cafe', 'Muffin', true), "
      "('chemist', 'Bandages', false)) AS v(merchant, name, categorized) ON v.merchant = r.merchant",
      userId);
  co_await testDb()->execSqlCoro(
      "WITH t AS (INSERT INTO tags (user_id, name) VALUES ($1, 'health') RETURNING id) "
      "INSERT INTO item_tags (item_id, tag_id) SELECT i.id, t.id FROM items i, t WHERE i.name = 'Bandages'",
      userId);
  co_return userId;
}

std::string names(const std::vector<ReceiptSummary> &receipts) {
  std::string all;
  for (const auto &receipt : receipts) {
    all += (all.empty() ? "" : " ") + receipt.merchant.value_or("?");
  }
  return all;
}

drogon::Task<std::string> search(int64_t userId, std::string query, ReceiptFilters given = {}) {
  PgSearchProvider provider(testDb());
  auto ids = co_await provider.search(userId, query, given, 50, 0);
  auto found = co_await service().receiptsByIds(userId, ids);
  co_return names(found);
}

} // namespace

TEST_CASE("list: each filter, and several together", "[browse]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    const auto category = co_await one("SELECT min(id) FROM categories WHERE user_id = $1 AND NOT is_income", userId);
    const auto tag = co_await one("SELECT id FROM tags WHERE user_id = $1", userId);
    const auto cash = co_await one("SELECT id FROM payment_methods WHERE user_id = $1 AND name = 'cash'", userId);
    using Given = std::map<std::string, std::string>;
    const std::vector<std::pair<Given, std::string>> cases{
        {Given{}, "waiting failed employer chemist cafe"},
        {Given{{"state", "processing"}}, "waiting"},
        {Given{{"state", "needs_review"}}, "chemist"},
        {Given{{"state", "scan_failed"}}, "failed"},
        {Given{{"state", "reviewed"}}, "employer cafe"},
        {Given{{"state", "review_queue"}}, "chemist failed"}, // oldest first
        {Given{{"from", "2026-11-15"}}, "employer chemist"},
        {Given{{"to", "2026-11-15"}}, "chemist cafe"},
        {Given{{"merchant", " harbour "}}, "cafe"},
        {Given{{"merchant", "0% c"}}, "cafe"},
        {Given{{"merchant", "h_m"}}, ""}, // a literal underscore, not any character
        {Given{{"kind", "income"}}, "employer"},
        {Given{{"direction", "outflow"}}, "waiting failed chemist cafe"},
        {Given{{"source", "recurring"}}, "employer"},
        {Given{{"tax_deductible", "true"}}, "chemist"},
        {Given{{"category_id", std::to_string(category)}}, "cafe"},
        {Given{{"tag_id", std::to_string(tag)}}, "chemist"},
        {Given{{"payment_method_id", std::to_string(cash)}}, "cafe"},
        {Given{{"kind", "purchase"}, {"from", "2026-11-01"}, {"tax_deductible", "false"}}, "cafe"},
    };
    auto receipts = service();
    for (const auto &[given, expected] : cases) {
      auto found = co_await receipts.listReceipts(userId, 50, 0, filters(given));
      INFO(filters(given).json());
      CHECK(names(found) == expected);
    }
    auto second = co_await receipts.listReceipts(userId, 1, 1);
    CHECK(names(second) == "failed");
  }());
}

TEST_CASE("list: each receipt names the others its items are linked to", "[browse]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    // The employer's payment gets two items, for the cafe's coffee and muffin: two links to one receipt.
    // The muffin is also for the coffee, which is a link within the cafe's own receipt.
    co_await testDb()->execSqlCoro(
        "INSERT INTO items (receipt_id, user_id, name, amount_cents) SELECT r.id, $1, n.name, 250 "
        "FROM receipts r, (VALUES ('coffee back'), ('muffin back')) AS n(name) WHERE r.merchant = 'employer'",
        userId);
    co_await testDb()->execSqlCoro(
        "INSERT INTO item_attributions (user_id, item_id, target_item_id) SELECT $1, a.id, t.id "
        "FROM (VALUES ('coffee back', 'Flat White'), ('muffin back', 'Muffin'), ('Muffin', 'Flat White')) "
        "AS v(item, target) JOIN items a ON a.name = v.item JOIN items t ON t.name = v.target",
        userId);
    auto receipts = service();
    auto all = co_await receipts.listReceipts(userId, 50, 0);
    std::map<std::string, nlohmann::json> linked;
    for (const auto &receipt : all) {
      linked[receipt.merchant.value_or("?")] = receipt.linkedReceipts;
    }
    // Both receipts show the link, once, and say which way it goes.
    REQUIRE(linked["employer"].size() == 1);
    CHECK(linked["employer"][0]["merchant"] == "cafe");
    CHECK(linked["employer"][0]["is_target"] == true);
    REQUIRE(linked["cafe"].size() == 1);
    CHECK(linked["cafe"][0]["merchant"] == "employer");
    CHECK(linked["cafe"][0]["is_target"] == false);
    CHECK(linked["cafe"][0]["kind"] == "income");
    CHECK(linked["cafe"][0]["purchase_date"] == "2026-12-01");
    CHECK(linked["cafe"][0]["total_cents"] == 500);
    // A receipt without links has an empty list, not null.
    CHECK(linked["chemist"] == nlohmann::json::array());
  }());
}

TEST_CASE("list: receipts linked in both directions name each other once per direction", "[browse]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    co_await testDb()->execSqlCoro(
        "INSERT INTO items (receipt_id, user_id, name, amount_cents) SELECT r.id, $1, n.name, 250 "
        "FROM receipts r, (VALUES ('coffee back'), ('bonus')) AS n(name) WHERE r.merchant = 'employer'",
        userId);
    // No item is both a source and a target, so ItemService would accept these links too.
    co_await testDb()->execSqlCoro(
        "INSERT INTO item_attributions (user_id, item_id, target_item_id) SELECT $1, a.id, t.id "
        "FROM (VALUES ('coffee back', 'Flat White'), ('Muffin', 'bonus')) "
        "AS v(item, target) JOIN items a ON a.name = v.item JOIN items t ON t.name = v.target",
        userId);
    auto receipts = service();
    auto all = co_await receipts.listReceipts(userId, 50, 0);
    std::map<std::string, nlohmann::json> linked;
    for (const auto &receipt : all) {
      linked[receipt.merchant.value_or("?")] = receipt.linkedReceipts;
    }
    const std::map<std::string, std::string> pairs{{"employer", "cafe"}, {"cafe", "employer"}};
    for (const auto &[receipt, other] : pairs) {
      INFO(receipt);
      REQUIRE(linked[receipt].size() == 2);
      CHECK(linked[receipt][0]["merchant"] == other);
      CHECK(linked[receipt][0]["is_target"] == true); // targets come first
      CHECK(linked[receipt][1]["merchant"] == other);
      CHECK(linked[receipt][1]["is_target"] == false);
    }
  }());
}

TEST_CASE("list: unusable filters are refused", "[browse]") {
  const std::vector<std::pair<std::string, std::string>> bad{
      {"state", "done"},      {"kind", "gift"},      {"direction", "up"}, {"source", "fax"}, {"tax_deductible", "yes"},
      {"from", "2026-02-30"}, {"to", "yesterday"},   {"category_id", "0"}, {"tag_id", "3x"},
      {"payment_method_id", "99999999999999999999"}, {"counted", "transfer"}, {"currency", "dollars"},
      {"category_id", "none"}}; // "none" only means something with `counted`
  for (const auto &[name, value] : bad) {
    INFO(name << "=" << value);
    CHECK_THROWS_AS(filters({{name, value}}), ValidationError);
  }
}

TEST_CASE("search: every word, wherever it is, within the filters and the user's own receipts", "[browse]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    const std::vector<std::pair<std::string, std::string>> cases{
        {"hemi", "chemist"},     {"harbour", "cafe"},        {"SAM", "cafe"},
        {"flat", "cafe"},        {"muffin harbour", "cafe"}, {"muffin chemist", ""},
        {"100%", "cafe"},        {"%", "cafe"},              {"'; DROP TABLE items; --", ""},
        {"  ", "waiting failed employer chemist cafe"}};
    for (const auto &[query, expected] : cases) {
      auto found = co_await search(userId, query);
      INFO(query);
      CHECK(found == expected);
    }
    const auto reviewed = filters({{"state", "reviewed"}});
    auto narrowed = co_await search(userId, "e", reviewed);
    CHECK(narrowed == "employer cafe");

    auto strangerId = co_await newUser("stranger@example.com");
    auto hidden = co_await search(strangerId, "cafe");
    CHECK(hidden.empty());
    std::vector<int64_t> guessed{1, 2};
    auto byId = co_await service().receiptsByIds(strangerId, guessed);
    CHECK(byId.empty());
  }());
}

TEST_CASE("merchants: reviewed purchases only, latest first, with how the latest one was entered", "[browse]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    auto receipts = service();
    auto before = co_await receipts.recentMerchants(userId);
    REQUIRE(before.size() == 1);
    CHECK(before[0].name == "cafe");
    CHECK(before[0].suggestedCategoryId.has_value());
    CHECK(before[0].suggestedPaymentMethodId.has_value());

    auto shop = nlohmann::json::object();
    shop["merchant"] = "Bakery";
    shop["total_cents"] = 700;
    co_await receipts.createManual(userId, shop);
    shop["merchant"] = "CAFE";
    co_await receipts.createManual(userId, shop);
    // seed() dates its receipts a few seconds ahead, so put the new ones after them.
    co_await testDb()->execSqlCoro("UPDATE receipts SET created_at = created_at + interval '1 hour' WHERE id > 5");
    auto after = co_await receipts.recentMerchants(userId);
    REQUIRE(after.size() == 2);
    CHECK(after[0].name == "CAFE");
    CHECK_FALSE(after[0].suggestedCategoryId.has_value());
    CHECK(after[1].name == "Bakery");
  }());
}
