#include "MatchService.h"

#include "config/Env.h"
#include "db/InTransaction.h"
#include "receipts/Errors.h"
#include "receipts/ItemService.h"
#include "receipts/ReceiptStates.h"
#include "receipts/RowValues.h"
#include "scan/FieldComparison.h"

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

namespace receipt_scanner::receipts {

namespace {

using namespace row_values;

constexpr size_t kShortIdentifier = 6;
constexpr size_t kRepeatedIdentifier = 3;

struct Names {
  std::optional<std::string> merchant;
  std::optional<std::string> storeNameRaw;
};

Names namesOf(const drogon::orm::Row &row) { return {optString(row, "merchant"), optString(row, "store_name_raw")}; }

// Whether one receipt's merchant or store name is similar to another's. Remembers each pair of
// names, since a shop's receipts all carry the same few.
class NameComparer {
public:
  NameComparer(scan::MerchantMatcher &matcher, double threshold) : matcher_(matcher), threshold_(threshold) {}

  drogon::Task<bool> similar(Names a, Names b) {
    for (const auto &left : {a.merchant, a.storeNameRaw}) {
      for (const auto &right : {b.merchant, b.storeNameRaw}) {
        if (!left || !right) {
          continue;
        }
        const auto key = std::make_pair(*left, *right);
        auto known = scores_.find(key);
        if (known == scores_.end()) {
          const double score = co_await matcher_.similarity(*left, *right);
          known = scores_.emplace(key, score).first;
        }
        if (known->second >= threshold_) {
          co_return true;
        }
      }
    }
    co_return false;
  }

private:
  scan::MerchantMatcher &matcher_;
  double threshold_;
  std::map<std::pair<std::string, std::string>, double> scores_;
};

// One side of a merge.
struct Side {
  std::string kind;
  std::string direction;
  scan::ReceiptFacts facts;
  bool reviewed;
  bool busy; // waiting for a scan, or being scanned
  bool scanned; // has been scanned or reviewed at least once, so its fields mean something
  std::optional<double> fxRateToAud;
  std::optional<int64_t> recurringId;
  std::optional<int64_t> occurrenceOrdinal;
  int64_t itemCount;
  std::string version; // changes with anything above
};

// The client by value: a Transaction converts to a temporary DbClientPtr (see ItemService.cpp).
drogon::Task<Side> readSide(drogon::orm::DbClientPtr db, int64_t userId, int64_t receiptId) {
  auto result = co_await db->execSqlCoro(
      "SELECT kind, direction, total_cents, currency, merchant, store_name_raw, purchase_date::text AS purchase_date, "
      "reviewed_at IS NOT NULL AS reviewed, scan_state IN ($3, $4) AS busy, "
      "(proposed_at IS NOT NULL OR reviewed_at IS NOT NULL) AS scanned, fx_rate_to_aud::float8 AS fx_rate_to_aud, "
      "recurring_id, occurrence_ordinal::bigint AS occurrence_ordinal, "
      "(SELECT count(*) FROM items i WHERE i.receipt_id = r.id) AS item_count, "
      "concat_ws('|', updated_at, reviewed_at, proposed_at, scan_state) AS version "
      "FROM receipts r WHERE id = $1 AND user_id = $2",
      receiptId, userId, std::string(scan_state::kUploaded), std::string(scan_state::kScanning));
  if (result.empty()) {
    throw ReceiptNotFoundError();
  }
  const auto &row = result[0];
  Side side;
  side.kind = row["kind"].as<std::string>();
  side.direction = row["direction"].as<std::string>();
  side.facts.totalCents = row["total_cents"].as<int64_t>();
  side.facts.currency = row["currency"].as<std::string>();
  side.facts.merchant = optString(row, "merchant");
  side.facts.storeNameRaw = optString(row, "store_name_raw");
  side.facts.purchaseDate = optString(row, "purchase_date");
  side.reviewed = row["reviewed"].as<bool>();
  side.busy = row["busy"].as<bool>();
  side.scanned = row["scanned"].as<bool>();
  side.fxRateToAud = optDouble(row, "fx_rate_to_aud");
  side.recurringId = optInt(row, "recurring_id");
  side.occurrenceOrdinal = optInt(row, "occurrence_ordinal");
  side.itemCount = row["item_count"].as<int64_t>();
  side.version = row["version"].as<std::string>();
  co_return side;
}

void requireMergeable(const Side &target, const Side &source) {
  if (source.reviewed) {
    throw ValidationError("a reviewed receipt can't be merged into another one");
  }
  if (source.busy || target.busy) {
    throw ConflictError("wait for the scan to finish before merging");
  }
  if (!source.scanned) {
    throw ValidationError("this receipt has no details to merge yet -- its scan failed");
  }
  if (target.facts.currency != source.facts.currency) {
    throw ValidationError("receipts in different currencies can't be merged");
  }
  if (target.direction != source.direction ||
      rulesFor(target.kind).usesIncomeCategories != rulesFor(source.kind).usesIncomeCategories) {
    throw ValidationError("a " + source.kind + " can't be merged into a " + target.kind);
  }
}

} // namespace

MatchConfig MatchConfig::fromEnv() {
  MatchConfig config;
  config.totalAbsCents = std::stoll(config::envOr("MATCH_TOTAL_ABS_CENTS", std::to_string(config.totalAbsCents)));
  config.totalPct = std::stod(config::envOr("MATCH_TOTAL_PCT", std::to_string(config.totalPct)));
  config.merchantThreshold =
      std::stod(config::envOr("MERCHANT_MATCH_THRESHOLD", std::to_string(config.merchantThreshold)));
  return config;
}

drogon::Task<std::vector<ReceiptMatch>> MatchService::matches(int64_t userId, int64_t receiptId,
                                                              std::optional<int64_t> suggest) {
  auto selfRows = co_await db_->execSqlCoro(
      "SELECT merchant, store_name_raw, EXISTS (SELECT 1 FROM receipt_images WHERE receipt_id = r.id) AS has_image, "
      "EXISTS (SELECT 1 FROM receipt_identifiers WHERE receipt_id = r.id) AS has_identifier, "
      "(proposed_at IS NOT NULL OR reviewed_at IS NOT NULL) AS scanned "
      "FROM receipts r WHERE id = $1 AND user_id = $2",
      receiptId, userId);
  if (selfRows.empty()) {
    throw ReceiptNotFoundError();
  }
  const auto selfNames = namesOf(selfRows[0]);
  const bool selfHasImage = selfRows[0]["has_image"].as<bool>();
  const bool selfHasIdentifier = selfRows[0]["has_identifier"].as<bool>();
  std::vector<ReceiptMatch> found;
  if (!selfRows[0]["scanned"].as<bool>()) {
    co_return found;
  }
  NameComparer names(matcher_, config_.merchantThreshold);

  // Rule 1: the receipts of this merchant that share a usable number, per number.
  auto shared = co_await db_->execSqlCoro(
      "SELECT mine.value, mine.value_normalized, r.id, r.merchant, r.store_name_raw, "
      "COALESCE(r.purchase_date = s.purchase_date, false) AS same_date "
      "FROM receipt_identifiers mine "
      "JOIN receipt_identifiers other ON other.user_id = mine.user_id "
      "AND other.value_normalized = mine.value_normalized AND other.receipt_id <> mine.receipt_id "
      "JOIN receipts s ON s.id = mine.receipt_id JOIN receipts r ON r.id = other.receipt_id "
      "WHERE mine.receipt_id = $1 ORDER BY mine.value, r.id",
      receiptId);
  std::map<std::string, std::vector<int64_t>> holders; // the number as printed here -> other receipts
  for (const auto &row : shared) {
    const bool isShort = row["value_normalized"].as<std::string>().size() < kShortIdentifier;
    if (isShort && !row["same_date"].as<bool>()) {
      continue;
    }
    const bool sameMerchant = co_await names.similar(selfNames, namesOf(row));
    if (sameMerchant) {
      holders[row["value"].as<std::string>()].push_back(row["id"].as<int64_t>());
    }
  }
  std::map<int64_t, std::string> sharedNumber; // other receipt -> a number it shares
  for (const auto &[value, ids] : holders) {
    if (ids.size() + 1 >= kRepeatedIdentifier) {
      continue;
    }
    for (auto id : ids) {
      sharedNumber.emplace(id, value);
    }
  }

  // Every receipt that any rule could match, before the merchant is compared. The limit bounds the
  // comparisons; it keeps the closest dates.
  auto rows = co_await db_->execSqlCoro(
      "WITH candidates AS ("
      "SELECT r.id, r.merchant, r.store_name_raw, "
      "EXISTS (SELECT 1 FROM receipt_images WHERE receipt_id = r.id) AS has_image, "
      "EXISTS (SELECT 1 FROM receipt_identifiers WHERE receipt_id = r.id) AS has_identifier, "
      "EXISTS (SELECT 1 FROM receipt_identifiers a JOIN receipt_identifiers b ON b.value_normalized = a.value_normalized "
      "WHERE a.receipt_id = s.id AND b.receipt_id = r.id) AS shares_number, "
      "COALESCE(r.purchase_date = s.purchase_date, false) AS same_date, "
      "COALESCE(abs(r.purchase_date - s.purchase_date), 1000000)::bigint AS days_apart, "
      "abs(r.total_cents - s.total_cents) AS cents_apart, "
      "r.currency = s.currency AND r.direction = s.direction AS comparable, "
      "abs(r.total_cents - s.total_cents) <= GREATEST($3::bigint, round($4::float8 * r.total_cents)) AS similar_total "
      "FROM receipts s JOIN receipts r ON r.user_id = s.user_id AND r.id <> s.id "
      "WHERE s.id = $1 AND s.user_id = $2 AND (r.proposed_at IS NOT NULL OR r.reviewed_at IS NOT NULL)) "
      "SELECT * FROM candidates WHERE id = $5::bigint OR (comparable AND "
      "(shares_number OR ($6::boolean AND similar_total AND (NOT has_image OR same_date)))) "
      "ORDER BY id = $5::bigint DESC, shares_number DESC, days_apart, cents_apart, id LIMIT 200",
      receiptId, userId, config_.totalAbsCents, config_.totalPct, suggest.value_or(0), selfHasImage);

  struct Ranked {
    std::tuple<int, int64_t, int64_t, int64_t> rank; // tier, then days, cents and id: lowest first
    int64_t id;
    bool similarTotal;
    bool suggested;
  };
  std::vector<Ranked> ranked;
  for (const auto &row : rows) {
    const auto id = row["id"].as<int64_t>();
    const bool comparable = row["comparable"].as<bool>();
    const bool similarTotal = comparable && row["similar_total"].as<bool>();
    const bool hasImage = row["has_image"].as<bool>();
    const bool sharesNumber = comparable && sharedNumber.contains(id);
    const bool suggested = suggest == id;
    const bool alike = selfHasImage && similarTotal && (!hasImage || row["same_date"].as<bool>());
    bool matched = sharesNumber;
    if (!matched && alike) {
      matched = co_await names.similar(selfNames, namesOf(row));
    }
    if (!matched && !suggested) {
      continue;
    }
    // Two different numbers rank a pair lower but don't rule it out: the scanner can misread one.
    const bool numbersDiffer = !sharesNumber && selfHasIdentifier && row["has_identifier"].as<bool>();
    const int tier = suggested ? 0 : sharesNumber && similarTotal ? 1 : sharesNumber ? 3 : numbersDiffer ? 4 : 2;
    ranked.push_back(Ranked{
        std::make_tuple(tier, row["days_apart"].as<int64_t>(), row["cents_apart"].as<int64_t>(), id),
        id,
        similarTotal,
        suggested,
    });
  }
  std::sort(ranked.begin(), ranked.end(), [](const Ranked &a, const Ranked &b) { return a.rank < b.rank; });
  if (ranked.size() > kMaxMatches) {
    ranked.erase(ranked.begin() + kMaxMatches, ranked.end());
  }

  for (const auto &candidate : ranked) {
    auto receipt = co_await ReceiptService::findReceipt(db_, userId, candidate.id);
    if (!receipt) {
      continue; // deleted since the query above
    }
    auto images =
        co_await db_->execSqlCoro("SELECT id FROM receipt_images WHERE receipt_id = $1 ORDER BY created_at, id", candidate.id);
    std::vector<int64_t> imageIds;
    for (const auto &image : images) {
      imageIds.push_back(image["id"].as<int64_t>());
    }
    std::optional<std::string> number;
    if (auto it = sharedNumber.find(candidate.id); it != sharedNumber.end()) {
      number = it->second;
    }
    found.push_back(ReceiptMatch{std::move(*receipt), std::move(imageIds), std::move(number), candidate.similarTotal,
                                 candidate.suggested});
  }
  co_return found;
}

drogon::Task<ReceiptSummary> MatchService::mergeFrom(int64_t userId, int64_t targetId, int64_t sourceId) {
  if (targetId == sourceId) {
    throw ValidationError("a receipt can't be merged into itself");
  }
  // Compared before the transaction, because the matcher runs its own queries; the versions are
  // checked again once both rows are locked.
  const auto target = co_await readSide(db_, userId, targetId);
  const auto source = co_await readSide(db_, userId, sourceId);
  requireMergeable(target, source);
  const auto diff =
      co_await scan::contradictedFields(matcher_, config_.merchantThreshold, target.facts, source.facts);
  const bool staysReviewed = target.reviewed && diff.empty();
  const auto fxRate = target.fxRateToAud ? target.fxRateToAud : source.fxRateToAud;
  const auto audEquivalent = audEquivalentCents(target.facts.totalCents, fxRate);

  co_return co_await db::inTransaction(db_, [&](const db::TransactionPtr &transaction) -> drogon::Task<ReceiptSummary> {
    co_await transaction->execSqlCoro(
        "SELECT id FROM receipts WHERE id IN ($1, $2) AND user_id = $3 ORDER BY id FOR UPDATE", targetId, sourceId,
        userId);
    const auto lockedTarget = co_await readSide(transaction, userId, targetId);
    const auto lockedSource = co_await readSide(transaction, userId, sourceId);
    if (lockedTarget.version != target.version || lockedSource.version != source.version) {
      throw ConflictError("one of the receipts just changed -- reload and try again");
    }

    co_await transaction->execSqlCoro("UPDATE receipt_images SET receipt_id = $1 WHERE receipt_id = $2", targetId,
                                      sourceId);
    co_await transaction->execSqlCoro(
        "INSERT INTO receipt_identifiers (receipt_id, user_id, label, value) "
        "SELECT $1::bigint, user_id, label, value FROM receipt_identifiers WHERE receipt_id = $2 "
        "ON CONFLICT (receipt_id, value_normalized) DO NOTHING",
        targetId, sourceId);
    auto evidence = nlohmann::json::object();
    if (!diff.empty()) {
      evidence["scan_diff"] = diff;
    }
    if (lockedTarget.itemCount == 0) {
      co_await transaction->execSqlCoro("UPDATE items SET receipt_id = $1 WHERE receipt_id = $2", targetId, sourceId);
    } else if (!diff.empty()) {
      auto dropped = co_await ItemService(transaction).list(userId, sourceId);
      std::vector<ItemInput> found;
      for (const auto &item : dropped) {
        ItemInput input;
        input.name = item.name;
        input.quantity = item.quantity;
        input.amountCents = item.amountCents;
        input.categoryId = item.categoryId;
        input.tagIds = item.tagIds;
        found.push_back(std::move(input));
      }
      scan::addFoundItems(evidence["scan_diff"], found);
    }
    co_await transaction->execSqlCoro(
        "UPDATE recurring_transactions SET purchase_receipt_id = $1 WHERE purchase_receipt_id = $2", targetId, sourceId);
    co_await transaction->execSqlCoro(
        "UPDATE receipts t SET merchant = COALESCE(t.merchant, s.merchant), "
        "store_name_raw = COALESCE(t.store_name_raw, s.store_name_raw), "
        "purchase_date = COALESCE(t.purchase_date, s.purchase_date), "
        "payment_method_id = COALESCE(t.payment_method_id, s.payment_method_id), note = COALESCE(t.note, s.note), "
        "fx_rate_to_aud = $3::float8, aud_equivalent_cents = $4, "
        "raw_ocr_json = (COALESCE(s.raw_ocr_json, t.raw_ocr_json, '{}'::jsonb) - 'scan_diff') || $5::jsonb, "
        "scan_state = $6, scan_started_at = NULL, proposed_at = now(), "
        "reviewed_at = CASE WHEN $7::boolean THEN now() ELSE t.reviewed_at END, updated_at = now() "
        "FROM receipts s WHERE t.id = $1 AND s.id = $2",
        targetId, sourceId, fxRate, audEquivalent, evidence.dump(), std::string(scan_state::kIdle), staysReviewed);
    co_await transaction->execSqlCoro("DELETE FROM receipts WHERE id = $1", sourceId);
    if (!target.recurringId && source.recurringId) {
      // After the delete, since one occurrence of a recurring transaction can be on one receipt only.
      co_await transaction->execSqlCoro(
          "UPDATE receipts SET recurring_id = $1, occurrence_ordinal = $2::bigint WHERE id = $3", source.recurringId,
          source.occurrenceOrdinal, targetId);
    }
    auto merged = co_await ReceiptService::findReceipt(transaction, userId, targetId);
    co_return std::move(*merged);
  });
}

} // namespace receipt_scanner::receipts
