#pragma once

#include <compare>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mocheck {

struct Options {
  int d_unroll = 0; // 0 means loops are not cut off
  int d_timeoutSeconds = 60;
  bool d_weakCas = false;
  std::vector<std::string> d_compilerFlags;
};

enum class Model { rc11, imm };

struct EventId {
  int d_thread = 0;
  int d_index = 0;
  auto operator<=>(const EventId &) const = default;
};

/// A read or write in an execution.
struct Access {
  enum class From { nothing, initial_value, uninitialised, event };
  bool d_isRead = false;
  bool d_isRmw = false;
  std::string d_order;
  std::string d_variable; // empty for unnamed memory
  std::string d_value;
  From d_from = From::nothing;
  EventId d_source; // valid if d_from == From::event
};

struct Event {
  EventId d_id;
  std::string d_label; // as GenMC prints it
  std::optional<int> d_line;
  bool d_shown = false; // false for GenMC's own bookkeeping
  bool d_failedAssert = false;
  std::optional<Access> d_access; // empty for fences and failed asserts
};

struct Thread {
  int d_id = 0;
  std::optional<int> d_startedLine;
  std::vector<Event> d_events;
};

struct Failure {
  std::string d_error;
  std::string d_assertion;
  std::vector<Thread> d_threads;
  std::vector<EventId> d_culprits;

  const Event *find(EventId id) const;
};

struct CheckResult {
  enum class Status { pass, fail, unknown };
  Status d_status = Status::unknown;
  int d_executions = 0;
  std::string d_detail; // why the status is unknown
  Failure d_failure;
};

/// Header directories that stand in for the standard library during checking.
std::vector<std::string> include_dirs();

/// Explore every execution of the program `text` with GenMC. `fileName` decides
/// the language and is the name that events refer to, with unusual characters
/// replaced by underscores.
CheckResult run_genmc(std::string_view text, const std::string &fileName, const std::vector<std::string> &flags,
                      const Options &options, Model model = Model::rc11);

/// The name in the source of an order as GenMC abbreviates it, such as "acq".
std::string_view mode_name(std::string_view abbreviation);

} // namespace mocheck
