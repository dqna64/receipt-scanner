#pragma once

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <coroutine>
#include <memory>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace receipt_scanner::db {

using TransactionPtr = std::shared_ptr<drogon::orm::Transaction>;

// Commits, and resumes once Postgres has answered: true if it committed. Drogon has no commit
// call -- a transaction commits when its last reference goes -- so this gives up `transaction`,
// which must be the caller's only copy.
class CommitAwaiter {
public:
  explicit CommitAwaiter(TransactionPtr transaction) : transaction_(std::move(transaction)) {}

  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<> waiting) {
    auto transaction = std::move(transaction_);
    transaction->setCommitCallback(
        [outcome = std::make_shared<Outcome>(waiting, committed_)](bool committed) { outcome->settle(committed); });
    transaction.reset(); // may resume the coroutine on another thread: don't touch *this after it
  }
  bool await_resume() const noexcept { return committed_; }

private:
  // Drogon drops the callback uncalled if the transaction was already rolled back, for example by a
  // failed query whose exception was swallowed. The destructor then reports it, so nothing waits forever.
  class Outcome {
  public:
    Outcome(std::coroutine_handle<> waiting, bool &committed) : waiting_(waiting), committed_(committed) {}
    Outcome(const Outcome &) = delete;
    Outcome &operator=(const Outcome &) = delete;
    ~Outcome() { settle(false); }

    void settle(bool committed) {
      if (auto waiting = std::exchange(waiting_, nullptr)) {
        committed_ = committed;
        waiting.resume();
      }
    }

  private:
    std::coroutine_handle<> waiting_;
    bool &committed_;
  };

  TransactionPtr transaction_;
  bool committed_ = false;
};

template <typename T> struct TaskValue;
template <typename T> struct TaskValue<drogon::Task<T>> {
  using type = T;
};

// Runs `work(transaction)`, a coroutine, and returns its result once Postgres has confirmed the
// commit. Rolls back and rethrows if `work` throws; throws std::runtime_error if the commit fails.
// `work` must not keep a copy of the transaction.
template <typename Work>
auto inTransaction(drogon::orm::DbClientPtr db, Work work) -> std::invoke_result_t<Work &, const TransactionPtr &> {
  using Value = typename TaskValue<std::invoke_result_t<Work &, const TransactionPtr &>>::type;
  constexpr bool returnsValue = !std::is_void_v<Value>;
  [[maybe_unused]] std::conditional_t<returnsValue, std::optional<Value>, std::nullopt_t> result = std::nullopt;

  auto transaction = co_await db->newTransactionCoro();
  try {
    if constexpr (returnsValue) {
      result = co_await work(transaction);
    } else {
      co_await work(transaction);
    }
  } catch (...) {
    transaction->rollback();
    throw;
  }
  const bool committed = co_await CommitAwaiter(std::move(transaction));
  if (!committed) {
    throw std::runtime_error("the database did not commit the transaction");
  }
  if constexpr (returnsValue) {
    co_return std::move(*result);
  }
}

} // namespace receipt_scanner::db
