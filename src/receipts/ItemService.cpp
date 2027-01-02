#include "ItemService.h"

#include "db/InTransaction.h"
#include "receipts/RowValues.h"

#include <algorithm>
#include <map>

namespace receipt_scanner::receipts {

namespace {

using namespace row_values;

constexpr const char *kItemColumns =
    "id, receipt_id, name, quantity::float8 AS quantity, unit_price_cents, amount_cents, category_id";

// A row selected with kItemColumns -> Item, tags and links not yet filled in.
Item rowToItem(const drogon::orm::Row &row) {
  return Item{
      row["id"].as<int64_t>(),
      row["receipt_id"].as<int64_t>(),
      optString(row, "name"),
      optDouble(row, "quantity"),
      optInt(row, "unit_price_cents"),
      row["amount_cents"].as<int64_t>(),
      optInt(row, "category_id"),
      {},
      {},
      {},
      {},
  };
}

// The editable fields of a stored item, as the starting point for applyItemPatch.
ItemInput itemToInput(const Item &item) {
  return ItemInput{item.name,       item.quantity, item.unitPriceCents, item.amountCents,
                   item.categoryId, item.tagIds,   item.targetItemIds};
}

// The kind of receipt `receiptId`, which is also the ownership check for every item route:
// throws ReceiptNotFoundError unless the receipt is userId's.
//
// Transaction derives from DbClient, so these helpers run inside a transaction or on the plain
// client. The client is taken by value: passing a Transaction converts it to a temporary DbClientPtr,
// which a reference parameter would leave dangling in the coroutine frame.
drogon::Task<std::string> ownedReceiptKind(drogon::orm::DbClientPtr db, int64_t userId, int64_t receiptId) {
  auto result = co_await db->execSqlCoro("SELECT kind FROM receipts WHERE id = $1 AND user_id = $2", receiptId, userId);
  if (result.empty()) {
    throw ReceiptNotFoundError();
  }
  co_return result[0]["kind"].as<std::string>();
}

// The item's tag ids, ascending.
drogon::Task<std::vector<int64_t>> tagIdsFor(drogon::orm::DbClientPtr db, int64_t itemId) {
  auto result = co_await db->execSqlCoro("SELECT tag_id FROM item_tags WHERE item_id = $1 ORDER BY tag_id", itemId);
  std::vector<int64_t> ids;
  for (const auto &row : result) {
    ids.push_back(row["tag_id"].as<int64_t>());
  }
  co_return ids;
}

// The item's target item ids, ascending.
drogon::Task<std::vector<int64_t>> targetIdsFor(drogon::orm::DbClientPtr db, int64_t itemId) {
  auto result = co_await db->execSqlCoro(
      "SELECT target_item_id FROM item_attributions WHERE item_id = $1 ORDER BY target_item_id", itemId);
  std::vector<int64_t> ids;
  for (const auto &row : result) {
    ids.push_back(row["target_item_id"].as<int64_t>());
  }
  co_return ids;
}

// The links of the items matching `where` (on own = the item), one row per link and item: both the
// items that own is attributed to (is_target) and those attributed to it. addLink() reads a row.
std::string linkSelect(const std::string &where) {
  return "SELECT l.own_id, l.is_target, o.id, o.receipt_id, o.name, o.amount_cents, o.category_id, "
         "COALESCE(r.merchant, r.store_name_raw) AS merchant, r.purchase_date::text AS purchase_date, r.currency, "
         "r.kind FROM ("
         "SELECT own.id AS own_id, a.target_item_id AS other_id, true AS is_target "
         "FROM items own JOIN item_attributions a ON a.item_id = own.id WHERE " +
         where +
         " UNION ALL SELECT own.id, a.item_id, false "
         "FROM items own JOIN item_attributions a ON a.target_item_id = own.id WHERE " +
         where +
         ") l JOIN items o ON o.id = l.other_id JOIN receipts r ON r.id = o.receipt_id ORDER BY l.own_id, o.id";
}

void addLink(Item &item, const drogon::orm::Row &row) {
  LinkedItem other{
      row["id"].as<int64_t>(),
      row["receipt_id"].as<int64_t>(),
      optString(row, "name"),
      row["amount_cents"].as<int64_t>(),
      optInt(row, "category_id"),
      optString(row, "merchant"),
      optString(row, "purchase_date"),
      row["currency"].as<std::string>(),
      row["kind"].as<std::string>(),
  };
  if (row["is_target"].as<bool>()) {
    item.targetItemIds.push_back(other.id);
    item.targets.push_back(std::move(other));
  } else {
    item.targetedBy.push_back(std::move(other));
  }
}

// Reads an item back with its tags and links -- the response body of create/update.
drogon::Task<Item> fetchItem(drogon::orm::DbClientPtr db, int64_t itemId) {
  auto result = co_await db->execSqlCoro(std::string("SELECT ") + kItemColumns + " FROM items WHERE id = $1", itemId);
  auto item = rowToItem(result[0]);
  item.tagIds = co_await tagIdsFor(db, itemId);
  auto linkRows = co_await db->execSqlCoro(linkSelect("own.id = $1"), itemId);
  for (const auto &row : linkRows) {
    addLink(item, row);
  }
  co_return item;
}

// True if some item is attributed to itemId.
drogon::Task<bool> isTarget(drogon::orm::DbClientPtr db, int64_t itemId) {
  auto result = co_await db->execSqlCoro("SELECT 1 FROM item_attributions WHERE target_item_id = $1 LIMIT 1", itemId);
  co_return !result.empty();
}

// Replaces the item's whole tag set with tagIds, each of which must be userId's own tag.
drogon::Task<> replaceTags(const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t userId, int64_t itemId,
                           const std::vector<int64_t> &tagIds) {
  co_await transaction->execSqlCoro("DELETE FROM item_tags WHERE item_id = $1", itemId);
  for (auto tagId : tagIds) {
    auto owned = co_await transaction->execSqlCoro("SELECT 1 FROM tags WHERE id = $1 AND user_id = $2", tagId, userId);
    if (owned.empty()) {
      throw ValidationError("tag_ids contains a tag that does not exist");
    }
    co_await transaction->execSqlCoro("INSERT INTO item_tags (item_id, tag_id) VALUES ($1, $2)", itemId, tagId);
  }
}

} // namespace

drogon::Task<> ItemService::replaceTargets(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                           int64_t userId, int64_t receiptId, int64_t itemId,
                                           const std::vector<int64_t> &targetIds) {
  if (std::find(targetIds.begin(), targetIds.end(), itemId) != targetIds.end()) {
    throw ValidationError("an item can't be attributed to itself");
  }

  auto lockOrder = targetIds;
  lockOrder.push_back(itemId);
  std::sort(lockOrder.begin(), lockOrder.end());
  for (auto id : lockOrder) {
    auto row = co_await transaction->execSqlCoro(
        "SELECT i.receipt_id, i.amount_cents, r.reviewed_at IS NOT NULL AS reviewed FROM items i "
        "JOIN receipts r ON r.id = i.receipt_id WHERE i.id = $1 AND i.user_id = $2 FOR UPDATE OF i",
        id, userId);
    if (row.empty()) {
      throw ValidationError("target_item_ids contains an item that does not exist");
    }
    if (id == itemId) {
      continue;
    }
    if (row[0]["receipt_id"].as<int64_t>() != receiptId && !row[0]["reviewed"].as<bool>()) {
      throw ValidationError("target_item_ids contains an item on a receipt that hasn't been reviewed yet");
    }
    if (row[0]["amount_cents"].as<int64_t>() <= 0) {
      throw ValidationError("target_item_ids contains an item whose amount isn't positive");
    }
    if (!(co_await targetIdsFor(transaction, id)).empty()) {
      throw ValidationError("target_item_ids contains an item that has targets of its own");
    }
  }
  // Checked under the lock: an edit that targets this item has to lock it too, so it can't interleave.
  if (!targetIds.empty() && co_await isTarget(transaction, itemId)) {
    throw ValidationError("this item is a target of another item, so it can't have targets of its own");
  }

  co_await transaction->execSqlCoro("DELETE FROM item_attributions WHERE item_id = $1", itemId);
  for (auto targetId : targetIds) {
    co_await transaction->execSqlCoro(
        "INSERT INTO item_attributions (user_id, item_id, target_item_id) VALUES ($1, $2, $3)", userId, itemId,
        targetId);
  }
  if (!targetIds.empty()) {
    co_await requireSameCurrencyLinks(transaction, receiptId);
  }
}

drogon::Task<> ItemService::requireSameCurrencyLinks(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                                     int64_t receiptId) {
  auto mixed = co_await transaction->execSqlCoro(
      "SELECT 1 FROM item_attributions a JOIN items i ON i.id = a.item_id JOIN items t ON t.id = a.target_item_id "
      "JOIN receipts ir ON ir.id = i.receipt_id JOIN receipts tr ON tr.id = t.receipt_id "
      "WHERE (i.receipt_id = $1 OR t.receipt_id = $1) AND ir.currency <> tr.currency LIMIT 1",
      receiptId);
  if (!mixed.empty()) {
    throw ValidationError("items on receipts in different currencies can't be linked -- remove the link first");
  }
}

drogon::Task<> ItemService::requireCategoryFitsKind(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                                    int64_t userId, int64_t categoryId, const std::string &kind) {
  // FOR SHARE: holds off a concurrent is_income flip (CategoryService::update locks the row FOR
  // UPDATE) until this item write commits, so the fit checked here is the fit that's stored.
  auto result = co_await transaction->execSqlCoro(
      "SELECT is_income FROM categories WHERE id = $1 AND user_id = $2 FOR SHARE", categoryId, userId);
  if (result.empty()) {
    throw ValidationError("category_id does not exist");
  }
  if (!categoryFitsKind(result[0]["is_income"].as<bool>(), kind)) {
    throw ValidationError("items on a " + kind + " need " +
                          (rulesFor(kind).usesIncomeCategories ? "an income" : "an expense") + " category");
  }
}

drogon::Task<int64_t> ItemService::insert(const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t userId,
                                          int64_t receiptId, const std::string &receiptKind, const ItemInput &item) {
  if (item.categoryId) {
    co_await requireCategoryFitsKind(transaction, userId, *item.categoryId, receiptKind);
  }
  // quantity is NUMERIC; the explicit ::float8 matches the 8-byte double Drogon binds (same
  // param-size trap as the LIMIT/OFFSET casts in ReceiptService::listReceipts).
  auto result = co_await transaction->execSqlCoro(
      "INSERT INTO items (receipt_id, user_id, name, quantity, unit_price_cents, amount_cents, category_id) "
      "VALUES ($1, $2, $3, $4::float8, $5, $6, $7) RETURNING id",
      receiptId, userId, item.name, item.quantity, item.unitPriceCents, item.amountCents, item.categoryId);
  auto itemId = result[0]["id"].as<int64_t>();
  co_await replaceTags(transaction, userId, itemId, item.tagIds);
  if (!item.targetItemIds.empty()) {
    co_await replaceTargets(transaction, userId, receiptId, itemId, item.targetItemIds);
  }
  co_return itemId;
}

drogon::Task<std::vector<Item>> ItemService::list(int64_t userId, int64_t receiptId) {
  co_await ownedReceiptKind(db_, userId, receiptId);

  auto rows = co_await db_->execSqlCoro(
      std::string("SELECT ") + kItemColumns + " FROM items WHERE receipt_id = $1 ORDER BY id", receiptId);
  auto tagRows = co_await db_->execSqlCoro(
      "SELECT it.item_id, it.tag_id FROM item_tags it JOIN items i ON i.id = it.item_id "
      "WHERE i.receipt_id = $1 ORDER BY it.tag_id",
      receiptId);
  std::map<int64_t, std::vector<int64_t>> tagsByItem;
  for (const auto &row : tagRows) {
    tagsByItem[row["item_id"].as<int64_t>()].push_back(row["tag_id"].as<int64_t>());
  }
  auto linkRows = co_await db_->execSqlCoro(linkSelect("own.receipt_id = $1"), receiptId);

  std::vector<Item> items;
  std::map<int64_t, size_t> indexById;
  items.reserve(rows.size());
  for (const auto &row : rows) {
    auto item = rowToItem(row);
    item.tagIds = tagsByItem[item.id];
    indexById[item.id] = items.size();
    items.push_back(std::move(item));
  }
  for (const auto &row : linkRows) {
    // An item added between the queries has links here but isn't in the list.
    if (auto found = indexById.find(row["own_id"].as<int64_t>()); found != indexById.end()) {
      addLink(items[found->second], row);
    }
  }
  co_return items;
}

drogon::Task<Item> ItemService::create(int64_t userId, int64_t receiptId, const nlohmann::json &body) {
  auto input = parseNewItem(body);

  co_return co_await db::inTransaction(db_, [&](const db::TransactionPtr &transaction) -> drogon::Task<Item> {
    auto kind = co_await ownedReceiptKind(transaction, userId, receiptId);
    auto itemId = co_await insert(transaction, userId, receiptId, kind, input);
    auto item = co_await fetchItem(transaction, itemId);
    co_return item;
  });
}

drogon::Task<Item> ItemService::update(int64_t userId, int64_t receiptId, int64_t itemId, const nlohmann::json &body) {
  co_return co_await db::inTransaction(db_, [&](const db::TransactionPtr &transaction) -> drogon::Task<Item> {
    auto kind = co_await ownedReceiptKind(transaction, userId, receiptId);
    auto current = co_await transaction->execSqlCoro(
        std::string("SELECT ") + kItemColumns + " FROM items WHERE id = $1 AND receipt_id = $2 FOR UPDATE", itemId,
        receiptId);
    if (current.empty()) {
      throw NotFoundError("item not found");
    }

    auto item = itemToInput(rowToItem(current[0]));
    bool tagsGiven = false;
    bool targetsGiven = false;
    applyItemPatch(item, body, tagsGiven, targetsGiven);
    if (body.contains("category_id") && item.categoryId) {
      co_await requireCategoryFitsKind(transaction, userId, *item.categoryId, kind);
    }
    // The row lock above holds off a concurrent replaceTargets (it locks its targets FOR UPDATE),
    // so no new link to this item can appear between this check and the commit.
    if (item.amountCents <= 0 && co_await isTarget(transaction, itemId)) {
      throw ValidationError("this item is a target of another item, so its amount must stay positive");
    }

    co_await transaction->execSqlCoro(
        "UPDATE items SET name = $1, quantity = $2::float8, unit_price_cents = $3, amount_cents = $4, "
        "category_id = $5 WHERE id = $6",
        item.name, item.quantity, item.unitPriceCents, item.amountCents, item.categoryId, itemId);
    if (tagsGiven) {
      co_await replaceTags(transaction, userId, itemId, item.tagIds);
    }
    if (targetsGiven) {
      co_await replaceTargets(transaction, userId, receiptId, itemId, item.targetItemIds);
    }
    auto updated = co_await fetchItem(transaction, itemId);
    co_return updated;
  });
}

drogon::Task<> ItemService::remove(int64_t userId, int64_t receiptId, int64_t itemId) {
  co_await ownedReceiptKind(db_, userId, receiptId);
  auto result =
      co_await db_->execSqlCoro("DELETE FROM items WHERE id = $1 AND receipt_id = $2 RETURNING id", itemId, receiptId);
  if (result.empty()) {
    throw NotFoundError("item not found");
  }
}

} // namespace receipt_scanner::receipts
