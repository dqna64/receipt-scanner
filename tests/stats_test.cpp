// The Insights numbers and the CSV exports, on one dataset whose totals are worked out by hand.

#include "TestDb.h"
#include "auth/AuthService.h"
#include "receipts/Errors.h"
#include "receipts/ReceiptFilters.h"
#include "stats/CsvExport.h"
#include "stats/StatsService.h"

#include <catch2/catch_test_macros.hpp>
#include <drogon/utils/coroutine.h>

#include <algorithm>
#include <map>
#include <string>

using namespace receipt_scanner::stats;
using receipt_scanner::receipts::ReceiptFilters;
using receipt_scanner::receipts::ValidationError;

namespace {

const drogon::orm::DbClientPtr &testDb() {
  static drogon::orm::DbClientPtr client = receipt_scanner::test::newTestDbClient(/*connSize=*/1);
  return client;
}

const Period kYear = Period::financialYear(2027); // July 2026 to June 2027

// Fills the database with one user's receipts, and returns the user. Each receipt is there to test
// one rule, given beside it. Merchants double as the receipts' names, which the items below use.
drogon::Task<int64_t> seed() {
  co_await testDb()->execSqlCoro("TRUNCATE users, receipts RESTART IDENTITY CASCADE");
  receipt_scanner::auth::AuthService auth(testDb());
  auto user = co_await auth.registerUser("stats@example.com", "a-fine-password");
  const auto userId = user.userId;
  // Prepaid (stored_value): topping it up was the spending, so what it pays for must not count again.
  co_await testDb()->execSqlCoro("INSERT INTO payment_methods (user_id, name, stored_value) VALUES ($1, 'opal', true)",
                                 userId);
  // Every receipt is reviewed except "unreviewed", which still has a scan waiting (proposed_at).
  co_await testDb()->execSqlCoro(
      "INSERT INTO receipts (user_id, merchant, purchase_date, total_cents, kind, direction, currency, "
      "aud_equivalent_cents, tax_deductible, payment_method_id, source, proposed_at, reviewed_at) "
      "SELECT $1, v.merchant, v.day::date, v.total, v.kind, v.direction, v.currency, v.aud, v.tax, "
      "(SELECT id FROM payment_methods p WHERE p.user_id = $1 AND p.name = v.method), 'manual', "
      "CASE WHEN v.merchant = 'unreviewed' THEN now() END, CASE WHEN v.merchant <> 'unreviewed' THEN now() END "
      "FROM (VALUES "
      // Paid for everyone; "friend" pays part of it back in another month.
      "('dinner', '2026-12-05', 10000, 'purchase', 'outflow', 'AUD', NULL::bigint, false, 'card'), "
      "('friend', '2027-01-10', 3000, 'reimbursement', 'inflow', 'AUD', NULL, false, NULL), "
      // A repayment that nothing says what for.
      "('stranger', '2027-01-11', 500, 'reimbursement', 'inflow', 'AUD', NULL, false, NULL), "
      // Its items add up to 45.00 of the 50.00, so 5.00 has no category. Tax deductible.
      "('Supermarket', '2026-12-06', 5000, 'purchase', 'outflow', 'AUD', NULL, true, NULL), "
      // A refund, which reduces spend. Its item is linked to the supermarket's milk.
      "('returned', '2026-12-20', 700, 'refund', 'inflow', 'AUD', NULL, false, NULL), "
      "('employer', '2026-12-15', 200000, 'income', 'inflow', 'AUD', NULL, false, NULL), "
      // An expense paid to earn the salary.
      "('agent', '2026-12-16', 2000, 'purchase', 'outflow', 'AUD', NULL, false, NULL), "
      // A transfer: neither spend nor income, but it is on the card's statement.
      "('atm', '2026-12-17', 10000, 'transfer', 'outflow', 'AUD', NULL, false, 'card'), "
      // Paid with the prepaid card, and tax deductible.
      "('train', '2026-12-18', 400, 'purchase', 'outflow', 'AUD', NULL, true, 'opal'), "
      // Foreign, without and with an amount in AUD.
      "('tokyo', '2026-12-07', 600000, 'purchase', 'outflow', 'JPY', NULL, false, NULL), "
      "('newyork', '2026-12-08', 1000, 'purchase', 'outflow', 'USD', 1500, false, NULL), "
      // Neither of these two may count in any month, and nor may "late", which is linked to "undated".
      "('unreviewed', '2026-12-09', 99999, 'purchase', 'outflow', 'AUD', NULL, false, NULL), "
      "('undated', NULL, 123, 'purchase', 'outflow', 'AUD', NULL, false, NULL), "
      "('late', '2027-01-12', 50, 'reimbursement', 'inflow', 'AUD', NULL, false, NULL), "
      // The last day of the previous financial year.
      "('lastyear', '2026-06-30', 1100, 'purchase', 'outflow', 'AUD', NULL, true, NULL), "
      // A discount that doesn't divide evenly over its three items.
      "('thirds', '2026-11-01', 200, 'purchase', 'outflow', 'AUD', NULL, false, NULL)) "
      "AS v(merchant, day, total, kind, direction, currency, aud, tax, method)",
      userId);
  // `n` fixes the order of the ids, which decides which share of a split gets the odd cent.
  co_await testDb()->execSqlCoro(
      "INSERT INTO items (receipt_id, user_id, name, amount_cents, category_id) SELECT r.id, $1, v.name, v.amount, "
      "(SELECT id FROM categories c WHERE c.user_id = $1 AND c.name = v.category) "
      "FROM (VALUES (1, 'dinner', 'pho', 3000, 'dining/takeaway'), (2, 'dinner', 'steak', 6000, 'dining/takeaway'), "
      "(3, 'dinner', 'surcharge', 1000, 'fees & charges'), (4, 'friend', 'pho back', 3000, NULL), "
      "(5, 'stranger', 'thanks', 500, NULL), (6, 'Supermarket', 'milk', 3000, 'groceries'), "
      "(7, 'Supermarket', 'sponge', 1500, 'household'), (8, 'returned', 'milk back', 700, 'groceries'), "
      "(9, 'employer', 'Net pay', 200000, 'salary'), (10, 'agent', 'agent fee', 2000, 'fees & charges'), "
      "(11, 'train', 'trip', 400, 'transport'), (12, 'thirds', 'a', 100, 'groceries'), "
      "(13, 'thirds', 'b', 100, 'household'), (14, 'thirds', 'c', 100, 'transport'), "
      "(15, 'thirds', 'discount', -100, 'discounts'), (16, 'undated', 'mystery', 123, 'household'), "
      "(17, 'late', 'mystery back', 50, NULL)) AS v(n, merchant, name, amount, category) "
      "JOIN receipts r ON r.merchant = v.merchant ORDER BY v.n",
      userId);
  // (item, what it was for). An item with several targets is split over them by amount.
  co_await testDb()->execSqlCoro(
      "INSERT INTO item_attributions (user_id, item_id, target_item_id) SELECT $1, a.id, t.id "
      "FROM (VALUES ('surcharge', 'pho'), ('surcharge', 'steak'), ('pho back', 'pho'), ('agent fee', 'Net pay'), "
      "('discount', 'a'), ('discount', 'b'), ('discount', 'c'), ('mystery back', 'mystery'), "
      "('milk back', 'milk')) AS v(item, target) "
      "JOIN items a ON a.name = v.item JOIN items t ON t.name = v.target",
      userId);
  co_return userId;
}

using Amounts = std::map<std::string, int64_t>;

// The AUD rows of one side ("spend" or "income"), by category name. Money without a category is
// under "(reimbursement)" if it was paid back to the user, and "(none)" otherwise.
drogon::Task<Amounts> breakdown(int64_t userId, std::string side) {
  StatsService stats(testDb());
  auto totals = co_await stats.categories(userId, kYear);
  Amounts amounts;
  for (const auto &total : totals) {
    if (total.currency != "AUD" || total.side != side) {
      continue;
    }
    std::string name = total.isReimbursement ? "(reimbursement)" : "(none)";
    if (total.categoryId) {
      const int64_t id = *total.categoryId;
      auto rows = co_await testDb()->execSqlCoro("SELECT name FROM categories WHERE id = $1", id);
      name = rows[0]["name"].as<std::string>();
    }
    amounts[name] += total.amountCents;
  }
  co_return amounts;
}

int64_t sum(const Amounts &amounts) {
  int64_t total = 0;
  for (const auto &entry : amounts) {
    total += entry.second;
  }
  return total;
}

// "AUD 2026-12 16300/200000" is spend/income in cents; one line per currency and month.
std::vector<std::string> lines(const std::vector<MonthTotals> &months) {
  std::vector<std::string> all;
  for (const auto &m : months) {
    all.push_back(m.currency + " " + m.month + " " + std::to_string(m.spendCents) + "/" + std::to_string(m.incomeCents));
  }
  return all;
}

using Lines = std::vector<std::string>;

// "Supermarket 5000", one per receipt.
Lines lines(const std::vector<DeductibleReceipt> &receipts) {
  Lines all;
  for (const auto &r : receipts) {
    all.push_back(r.merchant.value_or("") + " " + std::to_string(r.amountCents));
  }
  return all;
}

} // namespace

TEST_CASE("stats: monthly spend and income per currency", "[stats]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    StatsService stats(testDb());
    // December: 100 dinner - 30 that the friend paid back in January + 50 supermarket - 7 refund. Not
    // the transfer, the train ride paid with a prepaid card, or the unreviewed receipt. The agent's 20
    // comes off the income it was paid for. January keeps the 5 that is linked to nothing. The 0.50 is
    // in no month, because the purchase it paid back isn't either.
    auto year = co_await stats.monthly(userId, kYear);
    const Lines expected{"AUD 2026-11 200/0", "AUD 2026-12 11300/198000", "AUD 2027-01 -500/0",
                         "JPY 2026-12 600000/0", "USD 2026-12 1000/0"};
    CHECK(lines(year) == expected);

    // Both ends of a period are included.
    Period lastDayOnly;
    lastDayOnly.from = "2026-06-30";
    lastDayOnly.to = "2026-06-30";
    auto lastYear = co_await stats.monthly(userId, lastDayOnly);
    const Lines june{"AUD 2026-06 1100/0"};
    CHECK(lines(lastYear) == june);

    // Without limits, only June 2026 is added. The undated receipt is in no month, so it is reported
    // separately.
    Period always;
    auto everything = co_await stats.monthly(userId, always);
    CHECK(everything.size() == expected.size() + 1);
    auto undated = co_await stats.undatedReceipts(userId);
    CHECK(undated.size() == 1);

    // December gains New York's 15.00 AUD. Tokyo has no rate, so it is counted as left out.
    auto combined = co_await stats.combined(userId, kYear);
    const Lines inAud{"AUD 2026-11 200/0", "AUD 2026-12 12800/198000", "AUD 2027-01 -500/0"};
    CHECK(lines(combined.months) == inAud);
    CHECK(combined.receiptsWithoutRate == 1);

    // Another user's id sees none of it.
    auto stranger = co_await stats.monthly(userId + 1, kYear);
    CHECK(stranger.empty());

    // A newer scan puts the dinner back in review. Its 100 stops counting, and so does the friend's 30.
    co_await testDb()->execSqlCoro(
        "UPDATE receipts SET proposed_at = reviewed_at + interval '1 second' WHERE merchant = 'dinner'");
    auto inReview = co_await stats.monthly(userId, kYear);
    CHECK(lines(inReview)[1] == "AUD 2026-12 4300/198000");
  }());
}

TEST_CASE("stats: categories add up to the totals", "[stats]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    // The surcharge joins the dishes, and the friend's 30 reduces dining. Groceries is 30 milk - 7
    // returned + 0.67 from "thirds", whose discount is split in three without losing a cent
    // (33 + 34 + 33). "(none)" is the 5.00 that Supermarket's items don't cover, and the stranger's 5 is
    // a repayment for nothing known.
    auto spend = co_await breakdown(userId, "spend");
    const Amounts expected{{"dining/takeaway", 7000}, {"groceries", 2367}, {"household", 1566},
                           {"transport", 67},         {"(none)", 500},     {"(reimbursement)", -500}};
    CHECK(spend == expected);
    CHECK(sum(spend) == 11000); // monthly()'s 200 + 11300 - 500
    // The agent's fee reduces the salary instead of counting as spend.
    auto income = co_await breakdown(userId, "income");
    const Amounts afterFee{{"salary", 198000}};
    CHECK(income == afterFee);
  }());
}

TEST_CASE("stats: trend by category and by merchant", "[stats]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    StatsService stats(testDb());
    auto rows = co_await testDb()->execSqlCoro(
        "SELECT id FROM categories WHERE user_id = $1 AND name = 'dining/takeaway'", userId);
    TrendFilter dining;
    dining.categoryId = rows[0]["id"].as<int64_t>();
    // The dishes and the surcharge, less the friend's 30, which counts in the dinner's month and not in
    // January.
    auto byCategory = co_await stats.trend(userId, kYear, dining);
    const Lines withFriend{"AUD 2026-12 7000/0"};
    CHECK(lines(byCategory) == withFriend);

    // The merchant matches in any case, and its total includes the 5.00 without a category.
    TrendFilter shop;
    shop.merchant = "supermarket";
    auto merchant = co_await stats.trend(userId, kYear, shop);
    const Lines wholeReceipt{"AUD 2026-12 5000/0"};
    CHECK(lines(merchant) == wholeReceipt);
    // Both filters have to match, and the supermarket sold no dining.
    dining.merchant = "supermarket";
    auto neither = co_await stats.trend(userId, kYear, dining);
    CHECK(neither.empty());
  }());
}

TEST_CASE("stats: History lists the transactions behind an amount", "[stats]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    // A category's name stands for its id.
    using Given = std::map<std::string, std::string>;
    const std::vector<std::pair<Given, std::string>> cases{
        // The friend's repayment is dated January, but counts in December with the dinner.
        {Given{{"counted", "spend"}, {"category_id", "dining/takeaway"}, {"to", "2026-12-31"}}, "dinner friend"},
        {Given{{"counted", "spend"}, {"category_id", "dining/takeaway"}, {"from", "2027-01-01"}}, ""},
        // Without `counted`, the category is an item's own, and the repayment has none.
        {Given{{"category_id", "dining/takeaway"}}, "dinner"},
        // No item says what the supermarket's last 5.00 was for. Tokyo and New York have no items at all.
        {Given{{"counted", "spend"}, {"category_id", "none"}, {"currency", "AUD"}, {"from", "2026-07-01"}},
         "Supermarket"},
        {Given{{"counted", "spend"}, {"category_id", "none"}, {"currency", "jpy"}}, "tokyo"},
        {Given{{"counted", "spend"}, {"category_id", "reimbursement"}}, "stranger"},
        // Not the train ride, which was paid with a prepaid card.
        {Given{{"counted", "spend"}, {"category_id", "transport"}}, "thirds"},
        {Given{{"counted", "income"}}, "agent employer"},
    };
    for (const auto &[given, expected] : cases) {
      auto values = given;
      const auto category = values.find("category_id");
      if (category != values.end()) {
        const std::string name = category->second;
        auto rows = co_await testDb()->execSqlCoro(
            "SELECT id::text AS id FROM categories WHERE user_id = $1 AND name = $2", userId, name);
        if (!rows.empty()) {
          category->second = rows[0]["id"].as<std::string>();
        }
      }
      const auto filters = ReceiptFilters::parse([&](const std::string &name) {
        const auto it = values.find(name);
        return it == values.end() ? std::string() : it->second;
      });
      const std::string sql = "SELECT COALESCE(string_agg(merchant, ' ' ORDER BY merchant), '') AS names "
                              "FROM v_receipt_state WHERE " + ReceiptFilters::condition();
      auto rows = co_await testDb()->execSqlCoro(sql, userId, filters.json());
      const auto found = rows[0]["names"].as<std::string>();
      INFO(filters.json());
      CHECK(found == expected);
    }
  }());
}

TEST_CASE("stats: payment methods balance both sides, and tax follows the financial year", "[stats]") {
  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    StatsService stats(testDb());
    auto methods = co_await stats.paymentMethods(userId, kYear);
    Lines found; // "debits/credits in <number of receipts>"
    for (const auto &m : methods) {
      if (m.currency == "AUD") {
        found.push_back(std::to_string(m.debitCents) + "/" + std::to_string(m.creditCents) + " in " +
                        std::to_string(m.numReceipts));
      }
    }
    // No method set; card, including the ATM transfer; opal, which spend leaves out.
    const Lines expected{"7200/204250 in 8", "20000/0 in 2", "400/0 in 1"};
    CHECK(found == expected);

    // "lastyear" is one day before this financial year, so it belongs to the one before.
    auto thisYear = co_await stats.deductibles(userId, kYear);
    // The train counts although spend leaves it out, and the returned milk takes its 7 off again.
    const Lines deductible{"Supermarket 5000", "train 400", "returned -700"};
    CHECK(lines(thisYear) == deductible);
    auto lastYear = co_await stats.deductibles(userId, Period::financialYear(2026));
    REQUIRE(lastYear.size() == 1);
    CHECK(lastYear[0].purchaseDate == "2026-06-30");

    // Say the stranger's 5 was for the milk and the pho, 30 each. Only the milk is deductible, so half
    // of the 5 comes off.
    co_await testDb()->execSqlCoro(
        "INSERT INTO item_attributions (user_id, item_id, target_item_id) SELECT $1, a.id, t.id "
        "FROM items a, items t WHERE a.name = 'thanks' AND t.name IN ('milk', 'pho')",
        userId);
    auto withStranger = co_await stats.deductibles(userId, kYear);
    REQUIRE(withStranger.size() == 4);
    CHECK(lines(withStranger)[3] == "stranger -250");

    // While the supermarket's receipt is back in review, neither it nor what was paid back counts.
    co_await testDb()->execSqlCoro(
        "UPDATE receipts SET proposed_at = reviewed_at + interval '1 second' WHERE merchant = 'Supermarket'");
    auto inReview = co_await stats.deductibles(userId, kYear);
    const Lines onlyTrain{"train 400"};
    CHECK(lines(inReview) == onlyTrain);
  }());
}

TEST_CASE("stats: unusable periods are refused", "[stats]") {
  const auto period = [](const std::string &from, const std::string &to) {
    return Period::parse([=](const std::string &name) { return name == "from" ? from : to; });
  };
  // An empty parameter means no limit; a period of one day is fine.
  CHECK_FALSE(period("", "").from.has_value());
  CHECK(period("2026-07-01", "2026-07-01").to == "2026-07-01");
  // Backwards, a day that doesn't exist, and text that isn't a date.
  CHECK_THROWS_AS(period("2026-07-02", "2026-07-01"), ValidationError);
  CHECK_THROWS_AS(period("2026-02-30", ""), ValidationError);
  CHECK_THROWS_AS(period("", "'; --"), ValidationError);
}

TEST_CASE("export: quoting, formulas and amounts", "[stats]") {
  // Commas, quotes and line breaks would end the field early, so such a field is quoted.
  const std::vector<std::string> fields{"plain", "a,b", "say \"hi\"", "two\nlines", ""};
  CHECK(csvLine(fields) == "plain,\"a,b\",\"say \"\"hi\"\"\",\"two\nlines\",\r\n");
  // A spreadsheet runs text that starts with = or @ as a formula; the apostrophe makes it plain text.
  CHECK(csvText("=HYPERLINK(\"http://x\")") == "'=HYPERLINK(\"http://x\")");
  CHECK(csvText("@sam - Beem") == "'@sam - Beem");
  CHECK(csvText("Coles") == "Coles");

  drogon::sync_wait([]() -> drogon::Task<> {
    auto userId = co_await seed();
    CsvExport exporter(testDb());
    auto receipts = co_await exporter.receipts(userId, kYear);
    CHECK(std::count(receipts.begin(), receipts.end(), '\n') == 14); // the header, and 13 reviewed receipts this year
    // The empty fields are the printed name, payment method, document numbers and note.
    CHECK(receipts.find(",2026-12-06,purchase,outflow,Supermarket,,AUD,50.00,50.00,,yes,50.00,,,manual\r\n") !=
          std::string::npos);
    // The returned milk takes its 7.00 off the tax total; the friend's 30 was for nothing deductible.
    CHECK(receipts.find(",returned,,AUD,7.00,7.00,,no,-7.00,,,manual\r\n") != std::string::npos);
    CHECK(receipts.find(",friend,,AUD,30.00,30.00,,no,,,,manual\r\n") != std::string::npos);
    CHECK(receipts.find("unreviewed") == std::string::npos);
    auto items = co_await exporter.items(userId, kYear);
    // The discount names the three items it was for, by id; they name nothing.
    CHECK(items.find(",thirds,purchase,AUD,discount,,-1.00,discounts,,no,12 a; 13 b; 14 c\r\n") != std::string::npos);
    CHECK(items.find(",thirds,purchase,AUD,a,,1.00,groceries,,no,\r\n") != std::string::npos);

    // Unlike the monthly totals, an export without limits has the undated receipt too.
    Period always;
    auto everything = co_await exporter.receipts(userId, always);
    CHECK(everything.find("undated") != std::string::npos);
  }());
}
