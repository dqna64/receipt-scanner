#pragma once

#include "receipts/ReceiptService.h"
#include "scan/MerchantMatcher.h"

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace receipt_scanner::receipts {

struct MatchConfig {
  // Two totals are similar when they differ by at most the larger of these two allowances.
  int64_t totalAbsCents = 200;
  double totalPct = 0.05; // of the candidate's total
  double merchantThreshold = 0.3; // min MerchantMatcher similarity

  // MATCH_TOTAL_ABS_CENTS, MATCH_TOTAL_PCT, MERCHANT_MATCH_THRESHOLD.
  static MatchConfig fromEnv();
};

// Another receipt that may be the same transaction. With images it is a possible duplicate; with
// none, it is a recorded transaction that this receipt may be the document for.
struct ReceiptMatch {
  ReceiptSummary receipt;
  std::vector<int64_t> imageIds;
  std::optional<std::string> sharedIdentifier; // the document number both have, as on this receipt
  bool similarTotal;
  bool suggested; // included because the caller asked for it, not (only) because a rule matched
};

// Finds and merges receipts that describe one transaction (spec Dedupe). Matches are computed on
// read and stored nowhere, and nothing is merged without the user asking for it.
class MatchService {
public:
  MatchService(drogon::orm::DbClientPtr db, scan::MerchantMatcher &matcher, MatchConfig config)
      : db_(std::move(db)), matcher_(matcher), config_(config) {}

  // GET /receipts/:id/matches: at most kMaxMatches, the likeliest first. A match has the same
  // currency and direction, a similar merchant, and one of:
  // 1. a document number in common, whatever the dates and totals;
  // 2. no image, while this receipt has one, and a similar total, whatever the dates;
  // 3. an image, as this receipt has, the same date and a similar total.
  // A number under 6 characters counts only between receipts of the same date (order numbers
  // restart), and one on 3 or more of the merchant's receipts not at all (an account number).
  // `suggest` is the id of a receipt of userId's to list first even if no rule matches it.
  // Throws ReceiptNotFoundError.
  drogon::Task<std::vector<ReceiptMatch>> matches(int64_t userId, int64_t receiptId,
                                                  std::optional<int64_t> suggest = std::nullopt);

  // POST /receipts/:id/merge-from: moves everything the source has onto the target, then deletes the
  // source. The target's own values win: the source fills only its empty fields, and gives its items
  // only if the target has none. Images (past the per-receipt cap too) and document numbers are
  // added to the target's. If the source contradicts a reviewed target, the target goes back to
  // review with a scan_diff, exactly as after a verify scan; if not, it stays reviewed. When the
  // totals differ, the scan_diff lists the source's items that the target didn't take.
  //
  // The source must not be reviewed, so no item on another receipt can be linked to its items.
  // Throws ReceiptNotFoundError; ValidationError for a reviewed source, one receipt given twice, or
  // two that differ in currency, direction or income side; ConflictError if either is waiting for a
  // scan or changes meanwhile.
  drogon::Task<ReceiptSummary> mergeFrom(int64_t userId, int64_t targetId, int64_t sourceId);

  static constexpr size_t kMaxMatches = 5;

private:
  drogon::orm::DbClientPtr db_;
  scan::MerchantMatcher &matcher_;
  MatchConfig config_;
};

} // namespace receipt_scanner::receipts
