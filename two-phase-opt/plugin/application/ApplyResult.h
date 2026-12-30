// What happened to one recommendation.
#pragma once
#include <string>
#include <utility>

namespace airec {

struct ApplyResult {
  bool d_isApplied = false;
  std::string d_message{}; // what changed, or why nothing did

  static ApplyResult applied(std::string message) { return {true, std::move(message)}; }

  static ApplyResult rejected(std::string reason) { return {false, std::move(reason)}; }
};

} // namespace airec
