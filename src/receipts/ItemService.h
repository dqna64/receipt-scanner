#pragma once

#include "receipts/Errors.h"
#include "receipts/LedgerInput.h"

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace receipt_scanner::receipts {

// The item at the other end of an attribution link, with enough of its receipt to name it to the user.
struct LinkedItem {
  int64_t id;
  int64_t receiptId;
  std::optional<std::string> name;
  int64_t amountCents;
  std::optional<int64_t> categoryId;
  std::optional<std::string> merchant; // the receipt's merchant, else its raw store name
  std::optional<std::string> purchaseDate;
  std::string currency;
  std::string kind; // the receipt's
};

struct Item {
  int64_t id;
  int64_t receiptId;
  std::optional<std::string> name;
  std::optional<double> quantity;
  std::optional<int64_t> unitPriceCents;
  int64_t amountCents;
  std::optional<int64_t> categoryId;
  std::vector<int64_t> tagIds;
  std::vector<int64_t> targetItemIds; // ascending
  std::vector<LinkedItem> targets;    // the same items, in the same order
  std::vector<LinkedItem> targetedBy; // the items attributed to this one, by id
};

// Every method resolves the receipt under userId first (missing or not-owned ->
// ReceiptNotFoundError), and an item id that isn't on that receipt -> NotFoundError. Referenced
// categories/tags must belong to userId (ValidationError otherwise -- the schema's FKs alone would
// happily accept another tenant's id). items.user_id is a copy of the receipt's, which the
// schema enforces; it exists so item_attributions' FKs can keep a link within one user.
//
// Attribution rules (spec Item attribution), all ValidationError: a target is one of userId's
// items, on the same receipt or on a reviewed one (an extraction rescan replaces an unreviewed
// receipt's items, which would drop the link), with a positive amount (the attributed view splits
// by target amounts) and in the item's own currency (amounts in two currencies can't be split or
// netted); an item with targets is never a target itself (no chains, so no cycles);
// and an item that is a target keeps a positive amount.
class ItemService {
public:
  explicit ItemService(drogon::orm::DbClientPtr db) : db_(std::move(db)) {}

  // GET /receipts/:id/items, in creation order.
  drogon::Task<std::vector<Item>> list(int64_t userId, int64_t receiptId);
  // POST /receipts/:id/items.
  drogon::Task<Item> create(int64_t userId, int64_t receiptId, const nlohmann::json &body);
  // PATCH /receipts/:id/items/:item_id -- partial (see applyItemPatch).
  drogon::Task<Item> update(int64_t userId, int64_t receiptId, int64_t itemId, const nlohmann::json &body);
  // DELETE /receipts/:id/items/:item_id. Its item_tags rows and attribution links, both ways, go
  // with it (ON DELETE CASCADE).
  drogon::Task<> remove(int64_t userId, int64_t receiptId, int64_t itemId);

  // Inserts one validated item (category fit + tag ownership checked) and returns its id. Also
  // used by ReceiptService::createManual, inside its transaction.
  static drogon::Task<int64_t> insert(const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t userId,
                                      int64_t receiptId, const std::string &receiptKind, const ItemInput &item);
  // Replaces item itemId's (on receipt receiptId) whole target set with targetIds after checking
  // the attribution rules above. Locks the item and its targets first, in id order, so that two
  // concurrent edits can't build a chain between them. Also used by the scan worker.
  static drogon::Task<> replaceTargets(const std::shared_ptr<drogon::orm::Transaction> &transaction, int64_t userId,
                                       int64_t receiptId, int64_t itemId, const std::vector<int64_t> &targetIds);
  // Throws ValidationError if an attribution link to or from receiptId's items joins two currencies.
  // Call it after writing the change and with the items locked, so that a link and a currency edit
  // made at the same time can't both pass. Also used by ReceiptService::updateReceipt.
  static drogon::Task<> requireSameCurrencyLinks(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                                 int64_t receiptId);
  // Throws ValidationError unless categoryId is userId's and its expense/income side fits kind.
  static drogon::Task<> requireCategoryFitsKind(const std::shared_ptr<drogon::orm::Transaction> &transaction,
                                                int64_t userId, int64_t categoryId, const std::string &kind);

private:
  drogon::orm::DbClientPtr db_;
};

} // namespace receipt_scanner::receipts
