// What happened to one recommendation.
#pragma once
#include <string>
#include <utility>

namespace airec {

struct ApplyResult {
  bool d_isApplied = false;
  std::string d_message{}; // what changed, or why nothing did

  static ApplyResult applied(std::string Message) { return {true, std::move(Message)}; }

  static ApplyResult rejected(std::string Reason) { return {false, std::move(Reason)}; }
};

} // namespace airec
