#include "ReceiptController.h"

#include "controllers/Responses.h"
#include "receipts/AppServices.h"
#include "receipts/JsonInput.h"
#include "receipts/MatchService.h"
#include "receipts/ReceiptService.h"
#include "scan/ScanServices.h"
#include "storage/ImageNormalizer.h"

#include <drogon/MultiPart.h>
#include <drogon/drogon.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>

namespace receipt_scanner {

namespace {

using receipt_scanner::receipts::ImageConflict;
using receipt_scanner::receipts::ReceiptNotFoundError;
using receipt_scanner::receipts::ReceiptService;
using receipt_scanner::receipts::ReceiptSummary;
using receipt_scanner::receipts::TooManyImagesError;
using receipt_scanner::storage::ImageDecodeError;
using http::currentUserId;
using http::errorResponse;
using http::jsonResponse;
using http::nullable;

constexpr size_t kMaxImageBytes = 15 * 1024 * 1024; // 15MB/image, app-layer copy of Caddy's limit (spec)

drogon::HttpResponsePtr conflictResponse(const ImageConflict &conflict) {
  nlohmann::json body{{"error",
                        {{"code", "duplicate_image"},
                         {"message", "an image with identical content already exists"},
                         {"duplicate_of", {{"receipt_id", conflict.receiptId}, {"image_id", conflict.imageId}}}}}};
  return jsonResponse(drogon::k409Conflict, body);
}

nlohmann::json toJson(const ReceiptSummary &r) {
  nlohmann::json j{
      {"id", r.id},
      {"store_name_raw", nullable(r.storeNameRaw)},
      {"merchant", nullable(r.merchant)},
      {"purchase_date", nullable(r.purchaseDate)},
      {"total_cents", r.totalCents},
      {"direction", r.direction},
      {"currency", r.currency},
      {"kind", r.kind},
      {"scan_state", r.scanState},
      {"tax_deductible", r.taxDeductible},
      {"note", nullable(r.note)},
      {"source", r.source},
      {"payment_method_id", nullable(r.paymentMethodId)},
      {"fx_rate_to_aud", nullable(r.fxRateToAud)},
      {"aud_equivalent_cents", nullable(r.audEquivalentCents)},
      {"proposed_at", nullable(r.proposedAt)},
      {"reviewed_at", nullable(r.reviewedAt)},
      {"needs_review", r.needsReview},
      {"is_confirmed", r.isConfirmed},
      {"scan_diff", nullable(r.scanDiff)},
      {"identifiers", r.identifiers},
      {"created_at", r.createdAt},
      {"updated_at", r.updatedAt},
  };
  return j;
}

receipts::MatchService matchService() {
  return receipts::MatchService(drogon::app().getDbClient(), scan::merchantMatcher(), receipts::MatchConfig::fromEnv());
}

// The merge request's source_id. Throws ValidationError.
int64_t parseSourceId(const nlohmann::json &body) {
  namespace in = receipts::json_input;
  in::requireObject(body);
  in::rejectUnknownKeys(body, {"source_id"});
  const auto id = body.contains("source_id") ? in::nullableId(body["source_id"], "source_id") : std::nullopt;
  if (!id) {
    throw receipts::ValidationError("source_id is required");
  }
  return *id;
}

// Returns nullopt (and has already written an error response via callback) if any file is
// missing, oversized, or there are none at all -- the caller just returns in that case.
std::optional<std::vector<std::string>> extractImageFiles(
    const drogon::HttpRequestPtr &req, const std::function<void(const drogon::HttpResponsePtr &)> &callback) {
  drogon::MultiPartParser parser;
  if (parser.parse(req) != 0 || parser.getFiles().empty()) {
    callback(errorResponse(drogon::k400BadRequest, "invalid_request", "expected one or more multipart image files"));
    return std::nullopt;
  }

  std::vector<std::string> images;
  for (const auto &file : parser.getFiles()) {
    if (file.fileLength() > kMaxImageBytes) {
      callback(errorResponse(drogon::k400BadRequest, "file_too_large", "each image must be 15MB or smaller"));
      return std::nullopt;
    }
    images.emplace_back(file.fileData(), file.fileLength());
  }
  return images;
}

bool forceRequested(const drogon::HttpRequestPtr &req) {
  return req->getParameter("force") == "true";
}

// Shared by upload/addImages: the two image-specific client errors, then the common mapping
// (404 for a missing receipt, generic 500 for S3/Postgres/encode failures).
drogon::HttpResponsePtr imageWriteErrorResponse(std::exception_ptr error) {
  try {
    std::rethrow_exception(error);
  } catch (const TooManyImagesError &) {
    return errorResponse(drogon::k400BadRequest, "too_many_images", "this would exceed the per-receipt image cap");
  } catch (const ImageDecodeError &) {
    return errorResponse(drogon::k400BadRequest, "invalid_image", "could not decode image (JPEG, PNG or WebP expected)");
  } catch (...) {
    return http::errorResponseFor(std::current_exception());
  }
}

} // namespace

drogon::Task<> ReceiptController::upload(drogon::HttpRequestPtr req,
                                          std::function<void(const drogon::HttpResponsePtr &)> callback) {
  auto images = extractImageFiles(req, callback);
  if (!images.has_value()) {
    co_return;
  }

  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  try {
    auto result = co_await service.uploadReceipt(currentUserId(req), std::move(*images), forceRequested(req));
    if (std::holds_alternative<ImageConflict>(result)) {
      callback(conflictResponse(std::get<ImageConflict>(result)));
      co_return;
    }
    callback(jsonResponse(drogon::k201Created, {{"id", std::get<int64_t>(result)}}));
  } catch (...) {
    callback(imageWriteErrorResponse(std::current_exception()));
  }
}

drogon::Task<> ReceiptController::addImages(drogon::HttpRequestPtr req,
                                             std::function<void(const drogon::HttpResponsePtr &)> callback,
                                             int64_t id) {
  auto images = extractImageFiles(req, callback);
  if (!images.has_value()) {
    co_return;
  }

  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  try {
    auto result = co_await service.addImages(currentUserId(req), id, std::move(*images), forceRequested(req));
    if (std::holds_alternative<ImageConflict>(result)) {
      callback(conflictResponse(std::get<ImageConflict>(result)));
      co_return;
    }
    callback(jsonResponse(drogon::k200OK, {{"status", "ok"}}));
  } catch (...) {
    callback(imageWriteErrorResponse(std::current_exception()));
  }
}

drogon::Task<> ReceiptController::listImages(drogon::HttpRequestPtr req,
                                              std::function<void(const drogon::HttpResponsePtr &)> callback,
                                              int64_t id) {
  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  try {
    auto images = co_await service.listImages(currentUserId(req), id);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto &img : images) {
      arr.push_back({{"id", img.id}, {"created_at", img.createdAt}});
    }
    callback(jsonResponse(drogon::k200OK, arr));
  } catch (const ReceiptNotFoundError &) {
    callback(errorResponse(drogon::k404NotFound, "not_found", "receipt not found"));
  }
}

drogon::Task<> ReceiptController::list(drogon::HttpRequestPtr req,
                                        std::function<void(const drogon::HttpResponsePtr &)> callback) {
  int limit = 50;
  int offset = 0;
  if (!req->getParameter("limit").empty()) {
    limit = std::clamp(std::stoi(req->getParameter("limit")), 1, 200);
  }
  if (!req->getParameter("offset").empty()) {
    offset = std::max(0, std::stoi(req->getParameter("offset")));
  }

  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  using ListFilter = ReceiptService::ListFilter;
  const auto &state = req->getParameter("state");
  auto filter = ListFilter::All;
  if (state == "review_queue") {
    filter = ListFilter::ReviewQueue;
  } else if (state == "reviewed") {
    filter = ListFilter::Reviewed;
  } else if (!state.empty()) {
    callback(errorResponse(drogon::k400BadRequest, "invalid_state", "state must be review_queue or reviewed"));
    co_return;
  }
  auto result = co_await service.listReceipts(currentUserId(req), limit, offset, filter);
  nlohmann::json arr = nlohmann::json::array();
  for (const auto &r : result) {
    arr.push_back(toJson(r));
  }
  callback(jsonResponse(drogon::k200OK, arr));
}

drogon::Task<> ReceiptController::get(drogon::HttpRequestPtr req,
                                       std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id) {
  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  auto result = co_await service.getReceipt(currentUserId(req), id);
  if (!result.has_value()) {
    callback(errorResponse(drogon::k404NotFound, "not_found", "receipt not found"));
    co_return;
  }
  callback(jsonResponse(drogon::k200OK, toJson(*result)));
}

drogon::Task<> ReceiptController::remove(drogon::HttpRequestPtr req,
                                          std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id) {
  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  auto deleted = co_await service.deleteReceipt(currentUserId(req), id);
  if (!deleted) {
    callback(errorResponse(drogon::k404NotFound, "not_found", "receipt not found"));
    co_return;
  }
  callback(jsonResponse(drogon::k200OK, {{"status", "ok"}}));
}

drogon::Task<> ReceiptController::image(drogon::HttpRequestPtr req,
                                         std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id) {
  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  auto location = co_await service.findImage(id);
  // Ownership check happens here, not in the service: findImage deliberately doesn't take a
  // userId so it can return the owner for comparison -- missing OR not-owned both become a
  // plain 404 (spec API conventions: no existence leak).
  if (!location.has_value() || location->ownerUserId != currentUserId(req)) {
    callback(errorResponse(drogon::k404NotFound, "not_found", "image not found"));
    co_return;
  }

  auto bytes = co_await receipts::imageStore().get(location->imageKey);
  auto resp = drogon::HttpResponse::newHttpResponse();
  resp->setStatusCode(drogon::k200OK);
  resp->setContentTypeString("image/webp"); // every stored image is WebP -- normalization always re-encodes to it
  resp->addHeader("Cache-Control", "private, max-age=31536000, immutable");
  resp->setBody(std::move(bytes));
  callback(resp);
}

drogon::Task<> ReceiptController::createManual(drogon::HttpRequestPtr req,
                                                std::function<void(const drogon::HttpResponsePtr &)> callback) {
  auto body = http::parseBody(req);
  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  try {
    auto id = co_await service.createManual(currentUserId(req), body);
    callback(jsonResponse(drogon::k201Created, {{"id", id}}));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

drogon::Task<> ReceiptController::update(drogon::HttpRequestPtr req,
                                          std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id) {
  auto body = http::parseBody(req);
  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  try {
    auto updated = co_await service.updateReceipt(currentUserId(req), id, body);
    callback(jsonResponse(drogon::k200OK, toJson(updated)));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

drogon::Task<> ReceiptController::retryScan(drogon::HttpRequestPtr req,
                                             std::function<void(const drogon::HttpResponsePtr &)> callback,
                                             int64_t id) {
  ReceiptService service(drogon::app().getDbClient(), receipts::imageStore(), receipts::imageNormalizer());
  try {
    auto receipt = co_await service.retryScan(currentUserId(req), id);
    callback(jsonResponse(drogon::k200OK, toJson(receipt)));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

drogon::Task<> ReceiptController::matches(drogon::HttpRequestPtr req,
                                           std::function<void(const drogon::HttpResponsePtr &)> callback, int64_t id) {
  auto service = matchService();
  try {
    const auto suggest = req->getOptionalParameter<int64_t>("suggest");
    auto found = co_await service.matches(currentUserId(req), id, suggest);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto &match : found) {
      nlohmann::json entry;
      entry["receipt"] = toJson(match.receipt);
      entry["image_ids"] = match.imageIds;
      entry["shared_identifier"] = nullable(match.sharedIdentifier);
      entry["similar_total"] = match.similarTotal;
      entry["suggested"] = match.suggested;
      arr.push_back(std::move(entry));
    }
    callback(jsonResponse(drogon::k200OK, arr));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

drogon::Task<> ReceiptController::mergeFrom(drogon::HttpRequestPtr req,
                                             std::function<void(const drogon::HttpResponsePtr &)> callback,
                                             int64_t id) {
  auto service = matchService();
  try {
    const auto sourceId = parseSourceId(http::parseBody(req));
    auto merged = co_await service.mergeFrom(currentUserId(req), id, sourceId);
    callback(jsonResponse(drogon::k200OK, toJson(merged)));
  } catch (...) {
    callback(http::errorResponseFor(std::current_exception()));
  }
}

} // namespace receipt_scanner
