#pragma once

#include <chrono>
#include <string>
#include <vector>

namespace mocheck {

struct ProcessResult {
    enum class End { exited, signalled, timed_out, not_started };
    End end = End::not_started;
    int code = 0; // exit code, signal number or errno, depending on `end`
    std::string output;
};

/// Run a program without a shell and collect its stdout and stderr together.
ProcessResult run_process(const std::vector<std::string> &argv, std::chrono::seconds timeout);

/// Quote one argument for a POSIX shell.
std::string shell_quote(const std::string &arg);

/// The value of an environment variable, or `fallback` if it is not set.
std::string env_or(const char *name, std::string fallback);

} // namespace mocheck
