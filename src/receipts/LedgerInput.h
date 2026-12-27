#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "receipts/Kinds.h"

// Request bodies -> validated structs for manual entry, receipt PATCH and item CRUD, plus the
// transaction-kind rules that don't need the DB (spec Transaction kinds & stats rules). Checks
// that need the DB -- ownership of referenced ids, category-vs-kind fit -- live in the services.
// All throw ValidationError. Plain functions, never coroutines (see JsonInput.h).
namespace receipt_scanner::receipts {

// A printed number that identifies the transaction, such as an invoice or receipt number.
struct Identifier {
  std::optional<std::string> label{};  // as printed beside it ("Tax Invoice No."), if anything is
  std::string value{};                 // as printed
};

// Whether an identifier value can be stored: it needs a letter or digit, since values without one
// all normalize to the same empty string, and at most 100 bytes, to stay well inside Postgres's
// index entry size limit.
bool usableIdentifier(const std::string &value);

// The receipt fields a user can set via manual entry or PATCH.
struct EditableReceipt {
  std::string kind{kDefaultKind};
  std::string direction{*findKind(kDefaultKind)->canonicalDirection};
  int64_t totalCents = 0;
  std::string currency = "AUD";
  std::optional<std::string> merchant;
  std::optional<std::string> storeNameRaw;
  std::optional<std::string> purchaseDate;  // nullopt on manual entry -> today in Australia/Sydney
  std::optional<int64_t> paymentMethodId;
  bool taxDeductible = false;
  std::optional<std::string> note;
  std::optional<double> fxRateToAud;
  // PATCH only: the whole new list, or nullopt to keep the stored one.
  std::optional<std::vector<Identifier>> identifiers;
};

struct ItemInput {
  std::optional<std::string> name;
  std::optional<double> quantity;
  std::optional<int64_t> unitPriceCents;
  int64_t amountCents = 0;
  std::optional<int64_t> categoryId;
  std::vector<int64_t> tagIds;
  // The items this one was incurred for (spec Item attribution)
  std::vector<int64_t> targetItemIds;
};

struct ManualEntryInput {
  EditableReceipt receipt;
  // Exactly one of these is used: explicit items, or else ONE implicit item (name=merchant,
  // amount=total, category=categoryId). Categorization is item-level only, so a manual
  // entry's single "category" field is UI sugar for that implicit item.
  std::optional<int64_t> categoryId;
  std::vector<ItemInput> items;
};

// POST /receipts/manual's body. total_cents is required; kind defaults to kDefaultKind and
// direction to the kind's canonical one (required for transfer).
ManualEntryInput parseManualEntry(const nlohmann::json &body);

// Applies only the keys present in `body`; a JSON null clears a nullable field. Sets
// markReviewed when the body carries "reviewed": true (the only accepted value -- there is no
// un-review). Changing kind without sending direction re-derives it for the fixed kinds and
// keeps the current one for transfer.
void applyReceiptPatch(EditableReceipt &receipt, const nlohmann::json &body, bool &markReviewed);

// An item create body (also each element of manual entry's `items`). amount_cents is required.
ItemInput parseNewItem(const nlohmann::json &body);
// Same partial semantics as applyReceiptPatch; tagsGiven / targetsGiven are set when "tag_ids" /
// "target_item_ids" are present (each set is replaced wholesale, never merged).
void applyItemPatch(ItemInput &item, const nlohmann::json &body, bool &tagsGiven, bool &targetsGiven);

// The DB-free rules on a fully merged receipt: kind/direction consistency, tax_deductible only
// on purchases, fx rate only on non-AUD.
void validateReceipt(const EditableReceipt &receipt);

// Whether a category of that side may go on an item of a receipt of `kind` (KindRules::
// usesIncomeCategories; spec Review: the category picker filters by kind).
bool categoryFitsKind(bool categoryIsIncome, const std::string &kind);

// Computed once from the user-entered rate at entry/edit time, never recomputed live.
std::optional<int64_t> audEquivalentCents(int64_t totalCents, const std::optional<double> &fxRateToAud);

}  // namespace receipt_scanner::receipts
