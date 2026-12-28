#pragma once

#include <compare>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mocheck {

struct Options {
    int unroll = 0; // 0 means loops are not cut off
    int timeout_seconds = 60;
    bool weak_cas = false;
    std::vector<std::string> compiler_flags;
};

enum class Model { rc11, imm };

struct EventId {
    int thread = 0;
    int index = 0;
    auto operator<=>(const EventId &) const = default;
};

/// A read or write in an execution.
struct Access {
    enum class From { nothing, initial_value, uninitialised, event };
    bool is_read = false;
    bool is_rmw = false;
    std::string order;
    std::string variable; // empty for unnamed memory
    std::string value;
    From from = From::nothing;
    EventId source; // valid if from == From::event
};

struct Event {
    EventId id;
    std::string label; // as GenMC prints it
    std::optional<int> line;
    bool shown = false; // false for GenMC's own bookkeeping
    bool failed_assert = false;
    std::optional<Access> access; // empty for fences and failed asserts
};

struct Thread {
    int id = 0;
    std::optional<int> started_line;
    std::vector<Event> events;
};

struct Failure {
    std::string error;
    std::string assertion;
    std::vector<Thread> threads;
    std::vector<EventId> culprits;

    const Event *find(EventId id) const;
};

struct CheckResult {
    enum class Status { pass, fail, unknown };
    Status status = Status::unknown;
    int executions = 0;
    std::string detail; // why the status is unknown
    Failure failure;
};

/// Header directories that stand in for the standard library during checking.
std::vector<std::string> include_dirs();

/// Explore every execution of the program `text` with GenMC. `file_name` decides
/// the language and is the name that events refer to, with unusual characters
/// replaced by underscores.
CheckResult run_genmc(std::string_view text, const std::string &file_name,
                      const std::vector<std::string> &flags, const Options &options,
                      Model model = Model::rc11);

/// The name in the source of an order as GenMC abbreviates it, such as "acq".
std::string_view mode_name(std::string_view abbreviation);

} // namespace mocheck
