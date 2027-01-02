#include "ReceiptService.h"

#include "auth/TokenUtils.h"
#include "config/Env.h"
#include "db/InTransaction.h"
#include "receipts/ItemService.h"
#include "receipts/ReceiptStates.h"
#include "receipts/RowValues.h"

#include <drogon/drogon.h>
#include <sodium.h>


namespace receipt_scanner::receipts {

namespace {

// Same local-SHA256-hex pattern as auth/TokenUtils.cpp and storage/Sigv4Signer.cpp -- a
// handful of crypto helpers, each small enough that sharing one utility across modules
// would be more machinery than the three near-identical implementations it replaces.
std::string sha256Hex(const std::string &data) {
  unsigned char digest[crypto_hash_sha256_BYTES];
  crypto_hash_sha256(digest, reinterpret_cast<const unsigned char *>(data.data()), data.size());
  static const char *hex = "0123456789abcdef";
  std::string out;
  out.reserve(crypto_hash_sha256_BYTES * 2);
  for (unsigned char byte : digest) {
    out.push_back(hex[byte >> 4]);
    out.push_back(hex[byte & 0x0F]);
  }
  return out;
}

// MAX_IMAGES_PER_RECEIPT (default 8): the add-time cap on a receipt's image count.
int maxImagesPerReceipt() {
  return std::stoi(receipt_scanner::config::envOr("MAX_IMAGES_PER_RECEIPT", "8"));
}

// A fresh, unguessable S3 key: receipts/<user>/<receipt>/<random>.webp.
std::string generateImageKey(int64_t userId, int64_t receiptId) {
  return "receipts/" + std::to_string(userId) + "/" + std::to_string(receiptId) + "/" +
         auth::TokenUtils::generateToken(16) + ".webp";
}

using namespace row_values;

// ISO-8601 UTC (spec API conventions), independent of the server's TimeZone setting.
std::string isoUtc(const std::string &column) {
  return "to_char(" + column + " AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SS.MS\"Z\"') AS " + column;
}

// The receipts with an item linked to one of this receipt's items. Several links in one direction list
// a receipt once; links in both directions list it twice. is_target describes the listed receipt: true
// if this receipt's items point at it, false if its items point at this receipt.
const std::string kLinkedReceipts =
    "(SELECT COALESCE(json_agg(json_build_object('id', o.id, 'merchant', COALESCE(o.merchant, o.store_name_raw), "
    "'kind', o.kind, 'purchase_date', o.purchase_date, 'total_cents', o.total_cents, 'currency', o.currency, "
    "'is_target', l.is_target) ORDER BY l.is_target DESC, o.purchase_date, o.id), '[]') FROM ("
    "SELECT target.receipt_id, true AS is_target FROM items own JOIN item_attributions a ON a.item_id = own.id "
    "JOIN items target ON target.id = a.target_item_id WHERE own.receipt_id = v_receipt_state.id "
    "UNION SELECT source.receipt_id, false FROM items own JOIN item_attributions a ON a.target_item_id = own.id "
    "JOIN items source ON source.id = a.item_id WHERE own.receipt_id = v_receipt_state.id) l "
    "JOIN receipts o ON o.id = l.receipt_id WHERE o.id <> v_receipt_state.id)::text AS linked_receipts";

// Reads through v_receipt_state for needs_review/is_confirmed. NUMERIC fx_rate_to_aud as float8.
const std::string &receiptSelect() {
  static const std::string sql =
      "SELECT id, store_name_raw, merchant, purchase_date::text AS purchase_date, total_cents, direction, currency, "
      "kind, scan_state, tax_deductible, note, source, payment_method_id, "
      "fx_rate_to_aud::float8 AS fx_rate_to_aud, aud_equivalent_cents, " +
      isoUtc("proposed_at") + ", " + isoUtc("reviewed_at") + ", needs_review, is_confirmed, "
      "CASE WHEN needs_review THEN raw_ocr_json->'scan_diff' END::text AS scan_diff, "
      "(SELECT COALESCE(json_agg(json_build_object('label', i.label, 'value', i.value) ORDER BY i.label, i.value), '[]') "
      "FROM receipt_identifiers i WHERE i.receipt_id = v_receipt_state.id)::text AS identifiers, " +
      kLinkedReceipts + ", " +
      isoUtc("created_at") +
      ", " + isoUtc("updated_at") + " FROM v_receipt_state";
  return sql;
}

// A row selected with receiptSelect() -> ReceiptSummary.
ReceiptSummary rowToSummary(const drogon::orm::Row &row) {
  std::optional<nlohmann::json> scanDiff;
  if (auto text = optString(row, "scan_diff")) {
    scanDiff = nlohmann::json::parse(*text);
  }
  return ReceiptSummary{
      row["id"].as<int64_t>(),
      optString(row, "store_name_raw"),
      optString(row, "merchant"),
      optString(row, "purchase_date"),
      row["total_cents"].as<int64_t>(),
      row["direction"].as<std::string>(),
      row["currency"].as<std::string>(),
      row["kind"].as<std::string>(),
      row["scan_state"].as<std::string>(),
      row["tax_deductible"].as<bool>(),
      optString(row, "note"),
      row["source"].as<std::string>(),
      optInt(row, "payment_method_id"),
      optDouble(row, "fx_rate_to_aud"),
      optInt(row, "aud_equivalent_cents"),
      optString(row, "proposed_at"),
      optString(row, "reviewed_at"),
      row["needs_review"].as<bool>(),
      row["is_confirmed"].as<bool>(),
      std::move(scanDiff),
      nlohmann::json::parse(row["identifiers"].as<std::string>()),
      nlohmann::json::parse(row["linked_receipts"].as<std::string>()),
      row["created_at"].as<std::string>(),
      row["updated_at"].as<std::string>(),
  };
}

// The current editable fields of a receipt row -- updateReceipt's starting point for the patch.
EditableReceipt rowToEditable(const drogon::orm::Row &row) {
  EditableReceipt r;
  r.kind = row["kind"].as<std::string>();
  r.direction = row["direction"].as<std::string>();
  r.totalCents = row["total_cents"].as<int64_t>();
  r.currency = row["currency"].as<std::string>();
  r.merchant = optString(row, "merchant");
  r.storeNameRaw = optString(row, "store_name_raw");
  r.purchaseDate = optString(row, "purchase_date");
  r.paymentMethodId = optInt(row, "payment_method_id");
  r.taxDeductible = row["tax_deductible"].as<bool>();
  r.note = optString(row, "note");
  r.fxRateToAud = optDouble(row, "fx_rate_to_aud");
  return r;
}

} // namespace

drogon::Task<std::vector<ReceiptService::PreparedImage>> ReceiptService::prepareImages(
    const std::vector<std::string> &rawImages) {
  std::vector<PreparedImage> prepared;
  prepared.reserve(rawImages.size());

  for (const auto &raw : rawImages) {
    // Undecodable bytes (not JPEG/PNG/WebP, e.g. HEIC, which the pinned libvips build has no
    // decoder for) throw storage::ImageDecodeError straight out to the caller; the
    // controller translates it to a 400.
    auto normalized = co_await normalizer_.normalize(raw);
    auto hash = sha256Hex(normalized.bytes);
    prepared.push_back(PreparedImage{std::move(normalized), std::move(hash)});
  }

  co_return prepared;
}

drogon::Task<> ReceiptService::lockUserImages(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                              int64_t userId) {
  // Held until the transaction ends, so two concurrent writes for the same user (a double-tap
  // upload) can't both pass the dedup/cap checks before either commits. Per-user rather than
  // per-hash: a batch has several hashes, and taking several locks would need a fixed order to
  // avoid deadlock. Keyed on the bare user id -- the only advisory lock in the app so far.
  co_await transaction->execSqlCoro("SELECT pg_advisory_xact_lock($1::bigint)", userId);
}

drogon::Task<std::optional<ImageConflict>> ReceiptService::findConflict(
    const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t userId,
    const std::vector<PreparedImage> &prepared) {
  for (const auto &prep : prepared) {
    auto dup = co_await transaction->execSqlCoro(
        "SELECT id, receipt_id FROM receipt_images WHERE user_id = $1 AND image_sha256 = $2 LIMIT 1", userId,
        prep.sha256Hex);
    if (!dup.empty()) {
      co_return ImageConflict{dup[0]["receipt_id"].as<int64_t>(), dup[0]["id"].as<int64_t>()};
    }
  }
  co_return std::nullopt;
}

drogon::Task<> ReceiptService::storeImages(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                           int64_t userId, int64_t receiptId,
                                           const std::vector<PreparedImage> &prepared) {
  // S3 and Postgres aren't transactionally joined. S3 PUT before the DB insert that references
  // it, so a failure (the caller rolls back) leaves at worst orphaned S3 objects -- wasted
  // storage -- never a DB row pointing at an image that was never written.
  for (const auto &prep : prepared) {
    auto key = generateImageKey(userId, receiptId);
    co_await imageStore_.put(key, "image/webp", prep.normalized.bytes);
    co_await transaction->execSqlCoro(
        "INSERT INTO receipt_images (receipt_id, user_id, image_key, image_sha256) VALUES ($1, $2, $3, $4)",
        receiptId, userId, key, prep.sha256Hex);
  }
}

drogon::Task<std::variant<int64_t, ImageConflict>> ReceiptService::uploadReceipt(int64_t userId,
                                                                                  std::vector<std::string> images,
                                                                                  bool force) {
  if (static_cast<int64_t>(images.size()) > maxImagesPerReceipt()) {
    throw TooManyImagesError();
  }
  auto prepared = co_await prepareImages(images);

  const std::string provisionalKind(kDefaultKind);
  const std::string provisionalDirection(*rulesFor(kDefaultKind).canonicalDirection);
  co_return co_await db::inTransaction(db_, [&](const db::TransactionPtr &transaction) -> drogon::Task<std::variant<int64_t, ImageConflict>> {
    co_await lockUserImages(transaction, userId);
    if (!force) {
      auto conflict = co_await findConflict(transaction, userId, prepared);
      if (conflict) {
        co_return *conflict; // nothing written yet
      }
    }

    // Provisional kind/direction (spec: "receipts.kind: purchase (default)") -- the scan
    // overwrites these once it classifies the actual document type.
    auto receiptResult = co_await transaction->execSqlCoro(
        "INSERT INTO receipts (user_id, kind, direction, source, scan_state) "
        "VALUES ($1, $2, $3, $4, $5) RETURNING id",
        userId, provisionalKind, provisionalDirection, std::string(source::kScanned),
        std::string(scan_state::kUploaded));
    auto receiptId = receiptResult[0]["id"].as<int64_t>();

    co_await storeImages(transaction, userId, receiptId, prepared);
    co_return receiptId;
  });
}

drogon::Task<std::variant<std::monostate, ImageConflict>> ReceiptService::addImages(int64_t userId,
                                                                                     int64_t receiptId,
                                                                                     std::vector<std::string> images,
                                                                                     bool force) {
  auto owned = co_await db_->execSqlCoro("SELECT 1 FROM receipts WHERE id = $1 AND user_id = $2", receiptId, userId);
  if (owned.empty()) {
    throw ReceiptNotFoundError();
  }

  auto prepared = co_await prepareImages(images);

  co_return co_await db::inTransaction(db_, [&](const db::TransactionPtr &transaction) -> drogon::Task<std::variant<std::monostate, ImageConflict>> {
    co_await lockUserImages(transaction, userId);

    // Counted under the lock, so two concurrent adds can't both fit under the cap.
    auto countResult =
        co_await transaction->execSqlCoro("SELECT count(*) AS n FROM receipt_images WHERE receipt_id = $1", receiptId);
    auto currentCount = countResult[0]["n"].as<int64_t>();
    if (currentCount + static_cast<int64_t>(prepared.size()) > maxImagesPerReceipt()) {
      throw TooManyImagesError();
    }

    if (!force) {
      auto conflict = co_await findConflict(transaction, userId, prepared);
      if (conflict) {
        co_return *conflict; // nothing written yet
      }
    }

    co_await storeImages(transaction, userId, receiptId, prepared);
    // Queues the receipt for the scan worker, which (re-)scans its FULL image set.
    co_await transaction->execSqlCoro("UPDATE receipts SET scan_state = $1 WHERE id = $2",
                                      std::string(scan_state::kUploaded), receiptId);
    co_return std::monostate{};
  });
}

drogon::Task<> ReceiptService::validateReferences(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                                  int64_t userId, const EditableReceipt &receipt) {
  if (receipt.paymentMethodId) {
    auto owned = co_await transaction->execSqlCoro("SELECT 1 FROM payment_methods WHERE id = $1 AND user_id = $2",
                                                   *receipt.paymentMethodId, userId);
    if (owned.empty()) {
      throw ValidationError("payment_method_id does not exist");
    }
  }
}

drogon::Task<int64_t> ReceiptService::createManual(int64_t userId, const nlohmann::json &body) {
  auto input = parseManualEntry(body);
  const auto &r = input.receipt;
  const auto audEquivalent = audEquivalentCents(r.totalCents, r.fxRateToAud);

  co_return co_await db::inTransaction(db_, [&](const db::TransactionPtr &transaction) -> drogon::Task<int64_t> {
    co_await validateReferences(transaction, userId, r);

    // Born reviewed: reviewed_at set, proposed_at NULL -> is_confirmed immediately (spec Capture).
    // fx_rate_to_aud is NUMERIC; ::float8 matches the double Drogon binds.
    auto result = co_await transaction->execSqlCoro(
        "INSERT INTO receipts (user_id, kind, direction, total_cents, currency, merchant, purchase_date, "
        "payment_method_id, tax_deductible, note, fx_rate_to_aud, aud_equivalent_cents, source, scan_state, "
        "reviewed_at) "
        "VALUES ($1, $2, $3, $4, $5, $6, COALESCE($7::date, (now() AT TIME ZONE 'Australia/Sydney')::date), "
        "$8, $9, $10, $11::float8, $12, $13, $14, now()) RETURNING id",
        userId, r.kind, r.direction, r.totalCents, r.currency, r.merchant, r.purchaseDate, r.paymentMethodId,
        r.taxDeductible, r.note, r.fxRateToAud, audEquivalent, std::string(source::kManual),
        std::string(scan_state::kIdle));
    auto receiptId = result[0]["id"].as<int64_t>();

    if (input.items.empty()) {
      ItemInput implicitItem;
      implicitItem.name = r.merchant;
      implicitItem.amountCents = r.totalCents;
      implicitItem.categoryId = input.categoryId;
      co_await ItemService::insert(transaction, userId, receiptId, r.kind, implicitItem);
    } else {
      for (const auto &item : input.items) {
        co_await ItemService::insert(transaction, userId, receiptId, r.kind, item);
      }
    }
    co_return receiptId;
  });
}

drogon::Task<ReceiptSummary> ReceiptService::updateReceipt(int64_t userId, int64_t receiptId,
                                                           const nlohmann::json &body) {
  co_return co_await db::inTransaction(db_, [&](const db::TransactionPtr &transaction) -> drogon::Task<ReceiptSummary> {
    auto current = co_await transaction->execSqlCoro(
        "SELECT kind, direction, total_cents, currency, merchant, store_name_raw, purchase_date::text AS purchase_date, "
        "payment_method_id, tax_deductible, note, fx_rate_to_aud::float8 AS fx_rate_to_aud "
        "FROM receipts WHERE id = $1 AND user_id = $2 FOR UPDATE",
        receiptId, userId);
    if (current.empty()) {
      throw ReceiptNotFoundError();
    }
    auto r = rowToEditable(current[0]);
    const bool wasIncomeSide = rulesFor(r.kind).usesIncomeCategories;
    const auto oldCurrency = r.currency;
    bool markReviewed = false;
    applyReceiptPatch(r, body, markReviewed);

    co_await validateReferences(transaction, userId, r);
    const bool isIncomeSide = rulesFor(r.kind).usesIncomeCategories;
    if (isIncomeSide != wasIncomeSide) {
      // Every category on the receipt's items, locked FOR SHARE so none can flip its is_income
      // while this kind change commits (see CategoryService::update).
      auto itemCategories = co_await transaction->execSqlCoro(
          "SELECT c.is_income FROM items i JOIN categories c ON c.id = i.category_id "
          "WHERE i.receipt_id = $1 FOR SHARE OF c",
          receiptId);
      // A loop, not std::any_of: Drogon's result iterator claims random access but has no
      // operator-, which libstdc++'s any_of needs (Clang's libc++ doesn't, so only GCC fails).
      bool clash = false;
      for (const auto &row : itemCategories) {
        clash = clash || row["is_income"].as<bool>() != isIncomeSide;
      }
      if (clash) {
        throw ValidationError("this kind change would leave items in the wrong expense/income categories -- "
                              "recategorize them first");
      }
    }

    const bool currencyChanged = r.currency != oldCurrency;
    if (currencyChanged) {
      // Holds off a concurrent ItemService::replaceTargets, which locks both ends of a link.
      co_await transaction->execSqlCoro("SELECT id FROM items WHERE receipt_id = $1 ORDER BY id FOR UPDATE", receiptId);
    }

    const auto audEquivalent = audEquivalentCents(r.totalCents, r.fxRateToAud);
    co_await transaction->execSqlCoro(
        "UPDATE receipts SET kind = $1, direction = $2, total_cents = $3, currency = $4, merchant = $5, "
        "store_name_raw = $6, purchase_date = $7::date, payment_method_id = $8, tax_deductible = $9, note = $10, "
        "fx_rate_to_aud = $11::float8, aud_equivalent_cents = $12, updated_at = now(), "
        "reviewed_at = CASE WHEN $13 THEN now() ELSE reviewed_at END WHERE id = $14",
        r.kind, r.direction, r.totalCents, r.currency, r.merchant, r.storeNameRaw, r.purchaseDate, r.paymentMethodId,
        r.taxDeductible, r.note, r.fxRateToAud, audEquivalent, markReviewed, receiptId);
    if (currencyChanged) {
      co_await ItemService::requireSameCurrencyLinks(transaction, receiptId);
    }
    if (r.identifiers) {
      co_await replaceIdentifiers(transaction, userId, receiptId, *r.identifiers);
    }

    auto updated = co_await transaction->execSqlCoro(receiptSelect() + " WHERE id = $1", receiptId);
    auto summary = rowToSummary(updated[0]);
    co_return summary;
  });
}

drogon::Task<> ReceiptService::replaceIdentifiers(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                                  int64_t userId, int64_t receiptId,
                                                  const std::vector<Identifier> &identifiers) {
  co_await transaction->execSqlCoro("DELETE FROM receipt_identifiers WHERE receipt_id = $1", receiptId);
  for (const auto &identifier : identifiers) {
    if (!usableIdentifier(identifier.value)) {
      continue;
    }
    co_await transaction->execSqlCoro(
        "INSERT INTO receipt_identifiers (receipt_id, user_id, label, value) VALUES ($1, $2, $3, $4) "
        "ON CONFLICT (receipt_id, value_normalized) DO NOTHING",
        receiptId, userId, identifier.label, identifier.value);
  }
}

drogon::Task<ReceiptSummary> ReceiptService::retryScan(int64_t userId, int64_t receiptId) {
  auto requeued = co_await db_->execSqlCoro(
      "UPDATE receipts SET scan_state = $1, scan_attempts = 0, reclaim_count = 0, updated_at = now() "
      "WHERE id = $2 AND user_id = $3 AND scan_state = $4 RETURNING id",
      std::string(scan_state::kUploaded), receiptId, userId, std::string(scan_state::kScanFailed));
  auto receipt = co_await getReceipt(userId, receiptId);
  if (!receipt) {
    throw ReceiptNotFoundError();
  }
  if (requeued.empty()) {
    throw ConflictError("only a receipt in scan_failed can be retried");
  }
  co_return *receipt;
}

drogon::Task<std::optional<ReceiptSummary>> ReceiptService::getReceipt(int64_t userId, int64_t receiptId) {
  auto receipt = co_await findReceipt(db_, userId, receiptId);
  co_return receipt;
}

drogon::Task<std::optional<ReceiptSummary>> ReceiptService::findReceipt(drogon::orm::DbClientPtr db, int64_t userId,
                                                                        int64_t receiptId) {
  auto result = co_await db->execSqlCoro(receiptSelect() + " WHERE id = $1 AND user_id = $2", receiptId, userId);
  if (result.empty()) {
    co_return std::nullopt;
  }
  co_return rowToSummary(result[0]);
}

drogon::Task<std::vector<ReceiptSummary>> ReceiptService::listReceipts(int64_t userId, int limit, int offset,
                                                                       ReceiptFilters filters) {
  const std::string order = filters.isOldestFirst() ? "created_at, id" : "created_at DESC, id DESC";
  auto result = co_await db_->execSqlCoro(
      // Bare LIMIT/OFFSET placeholders have no column to infer a type from, so Postgres
      // defaults them to bigint -- explicit ::int casts keep that in sync with the int
      // (4-byte) binary params Drogon actually binds here, avoiding a param-size mismatch.
      receiptSelect() + " WHERE " + ReceiptFilters::condition() + " ORDER BY " + order +
          " LIMIT $3::int OFFSET $4::int",
      userId, filters.json(), limit, offset);
  std::vector<ReceiptSummary> out;
  out.reserve(result.size());
  for (const auto &row : result) {
    out.push_back(rowToSummary(row));
  }
  co_return out;
}

drogon::Task<std::vector<ReceiptSummary>> ReceiptService::receiptsByIds(int64_t userId, std::vector<int64_t> ids) {
  auto result = co_await db_->execSqlCoro(
      receiptSelect() + " JOIN jsonb_array_elements_text($2::jsonb) WITH ORDINALITY AS wanted(receipt_id, position) "
                        "ON v_receipt_state.id = wanted.receipt_id::bigint WHERE user_id = $1 ORDER BY wanted.position",
      userId, nlohmann::json(ids).dump());
  std::vector<ReceiptSummary> out;
  out.reserve(result.size());
  for (const auto &row : result) {
    out.push_back(rowToSummary(row));
  }
  co_return out;
}

drogon::Task<std::vector<RecentMerchant>> ReceiptService::recentMerchants(int64_t userId) {
  auto result = co_await db_->execSqlCoro(
      "SELECT merchant, payment_method_id, (SELECT CASE WHEN count(category_id) = count(*) "
      "AND min(category_id) = max(category_id) THEN min(category_id) END FROM items i WHERE i.receipt_id = latest.id) "
      "AS category_id FROM (SELECT DISTINCT ON (lower(merchant)) id, merchant, payment_method_id, created_at "
      "FROM v_receipt_state WHERE user_id = $1 AND is_confirmed AND kind = 'purchase' AND merchant IS NOT NULL "
      "ORDER BY lower(merchant), created_at DESC, id DESC) latest ORDER BY created_at DESC, id DESC LIMIT 200",
      userId);
  std::vector<RecentMerchant> out;
  for (const auto &row : result) {
    out.push_back(RecentMerchant{row["merchant"].as<std::string>(), optInt(row, "category_id"),
                                 optInt(row, "payment_method_id")});
  }
  co_return out;
}

drogon::Task<std::vector<ImageRef>> ReceiptService::listImages(int64_t userId, int64_t receiptId) {
  auto owned = co_await db_->execSqlCoro("SELECT 1 FROM receipts WHERE id = $1 AND user_id = $2", receiptId, userId);
  if (owned.empty()) {
    throw ReceiptNotFoundError();
  }

  auto result = co_await db_->execSqlCoro(
      "SELECT id, created_at FROM receipt_images WHERE receipt_id = $1 ORDER BY created_at", receiptId);
  std::vector<ImageRef> out;
  out.reserve(result.size());
  for (const auto &row : result) {
    out.push_back(ImageRef{row["id"].as<int64_t>(), row["created_at"].as<std::string>()});
  }
  co_return out;
}

drogon::Task<bool> ReceiptService::deleteReceipt(int64_t userId, int64_t receiptId) {
  // Ownership-scoped from the start (the JOIN), so this never reads another user's image
  // keys even transiently -- not just the final DELETE below.
  auto images = co_await db_->execSqlCoro(
      "SELECT ri.image_key FROM receipt_images ri JOIN receipts r ON r.id = ri.receipt_id "
      "WHERE ri.receipt_id = $1 AND r.user_id = $2",
      receiptId, userId);

  auto result =
      co_await db_->execSqlCoro("DELETE FROM receipts WHERE id = $1 AND user_id = $2 RETURNING id", receiptId, userId);
  if (result.empty()) {
    co_return false;
  }

  for (const auto &row : images) {
    try {
      co_await imageStore_.remove(row["image_key"].as<std::string>());
    } catch (const std::exception &e) {
      LOG_WARN << "ReceiptService::deleteReceipt: failed to remove S3 object " << row["image_key"].as<std::string>()
               << " after the DB row was already deleted: " << e.what();
    }
  }

  co_return true;
}

drogon::Task<std::optional<ImageLocation>> ReceiptService::findImage(int64_t imageId) {
  auto result = co_await db_->execSqlCoro(
      "SELECT ri.image_key, r.user_id FROM receipt_images ri JOIN receipts r ON r.id = ri.receipt_id "
      "WHERE ri.id = $1",
      imageId);
  if (result.empty()) {
    co_return std::nullopt;
  }
  co_return ImageLocation{result[0]["user_id"].as<int64_t>(), result[0]["image_key"].as<std::string>()};
}

} // namespace receipt_scanner::receipts
