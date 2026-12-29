#pragma once

#include <memory-order-checker/src/model_checker.h>
#include <memory-order-checker/src/sites.h>

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mocheck {

/// The values are the exit codes of the command-line program.
enum class Verdict {
  safe = 0,
  too_weak = 1,
  other_bug = 2,
  cause_unknown = 3,
  model_dependent = 4,
  inconclusive = 5,
};

std::string_view name(Verdict verdict);

struct Strengthening {
  Site d_site;
  Order d_needed;
};

using Fix = std::vector<Strengthening>; // changes that are needed together

struct Report {
  std::string d_file;
  Verdict d_verdict = Verdict::inconclusive;
  std::string d_reason;
  std::optional<Failure> d_failure;
  std::vector<Fix> d_fixes; // alternatives; any one is enough
  std::vector<std::string> d_notes;
};

/// Flags used for every program of this language.
std::vector<std::string> default_flags(const std::filesystem::path &path);

Report analyse(const std::filesystem::path &path, const Options &options);

} // namespace mocheck
