#pragma once

#include <memory-order-checker/src/model_checker.h>
#include <memory-order-checker/src/sites.h>

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace mocheck {

/// Finds the smallest strengthening that makes every execution pass.
class FixSearch {
public:
  using Check = std::function<CheckResult(const std::string &)>;
  using Status = CheckResult::Status;

  FixSearch(const Source &source, Check check) : source_(source), check_(std::move(check)) {}

  /// Alternative fixes of the same size. Empty if no order change helps, and
  /// nullopt if GenMC gave no answer for the strongest orders.
  std::optional<std::vector<Change>> run();

  /// True if GenMC gave no answer for some program that was tried.
  bool had_unknown() const;

private:
  Status status(const Change &change);

  bool passes(const Change &change) { return status(change) == Status::pass; }

  std::vector<Change> fixes_among(const std::vector<Change> &candidates);
  Change lower(Change change);

  const Source &source_;
  Check check_;
  mutable std::mutex mutex_;
  std::map<Change, Status> cache_; // guarded by mutex_
};

} // namespace mocheck
