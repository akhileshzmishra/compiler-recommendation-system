#include <memory-order-checker/src/model_checker.h>

#include <memory-order-checker/src/process.h>
#include <memory-order-checker/src/temp_dir.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <ranges>
#include <regex>
#include <stdexcept>
#include <system_error>

namespace mocheck {
namespace {

namespace fs = std::filesystem;

std::string shim_dir() { return env_or("MOCHECK_SHIM", MOCHECK_SHIM_DIR); }

} // namespace

TempDir::TempDir()
{
  std::string pattern = (fs::temp_directory_path() / "mocheck-XXXXXX").string();
  if (!mkdtemp(pattern.data()))
  {
    throw std::system_error(errno, std::generic_category(), "mkdtemp");
  }
  d_path = pattern;
}

TempDir::~TempDir()
{
  std::error_code ignored;
  fs::remove_all(d_path, ignored);
}

namespace {

/// Replace every character that could mean something to a shell.
std::string shell_safe_name(std::string name)
{
  constexpr std::string_view safe = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                    "0123456789._-";
  std::ranges::replace_if(name, [&](char c) { return !safe.contains(c); }, '_');
  return name;
}

int to_int(std::string_view text)
{
  int value = 0;
  std::from_chars(text.data(), text.data() + text.size(), value);
  return value;
}

int to_int(const std::ssub_match &m) { return to_int(m.str()); }

std::vector<std::string> split_lines(std::string_view text)
{
  std::vector<std::string> lines;
  for (auto part : text | std::views::split('\n'))
  {
    lines.emplace_back(part.begin(), part.end());
  }
  return lines;
}

/// The rest of the first line that starts with `prefix`, searching from `from`.
struct PrefixedLine {
  std::size_t d_index;
  std::string d_rest;
};

std::optional<PrefixedLine> find_line(const std::vector<std::string> &lines, std::string_view prefix,
                                      std::size_t from = 0)
{
  for (std::size_t i = from; i < lines.size(); ++i)
  {
    if (lines[i].starts_with(prefix))
    {
      return PrefixedLine{i, lines[i].substr(prefix.size())};
    }
  }
  return std::nullopt;
}

std::optional<Access> parse_access(const std::string &label)
{
  static const std::regex pattern(R"(([UC]?)([RW])(na|rlx|acq|rel|ar|sc)\s+\((.*), ([^,()]*)\))"
                                  R"((?: \[(INIT|BOTTOM|\((\d+), (\d+)\))\])?(?: \S+:\d+)?)");
  std::smatch m;
  if (!std::regex_match(label, m, pattern))
  {
    return std::nullopt;
  }
  Access a;
  a.d_isRmw = m.length(1) > 0;
  a.d_isRead = m.str(2) == "R";
  a.d_order = mode_name(m.str(3));
  a.d_variable = m.str(4);
  while (a.d_variable.ends_with('.')) // GenMC prints the wrapped member as "name."
  {
    a.d_variable.pop_back();
  }
  a.d_value = m.str(5);
  if (m.str(6) == "INIT")
  {
    a.d_from = Access::From::initial_value;
  }
  else if (m.str(6) == "BOTTOM")
  {
    a.d_from = Access::From::uninitialised;
  }
  else if (m[6].matched)
  {
    a.d_from = Access::From::event;
    a.d_source = {to_int(m[7]), to_int(m[8])};
  }
  return a;
}

/// Turn GenMC's error graph into per-thread lists of events.
std::vector<Thread> parse_graph(std::span<const std::string> lines, const std::string &fileName)
{
  static const std::regex header(R"(<-?\d+, (\d+)>.*)");
  static const std::regex event(R"(\s+\((\d+), (\d+)\): (.*))");
  static const std::regex place(R"((\S+):(\d+)$)");
  static const std::regex create(R"(THREAD_CREATE \[thread (\d+)\].*)");
  static const std::regex fence(R"(F(acq|rel|ar|sc)\b.*)");

  std::map<int, Thread> threads;
  std::map<int, int> started; // thread id to the line that created it
  Thread *current = nullptr;
  std::smatch m;
  for (const std::string &line : lines)
  {
    if (std::regex_match(line, m, header))
    {
      const int id = to_int(m[1]);
      current = &threads[id];
      current->d_id = id;
      continue;
    }
    if (line.starts_with("Coherence"))
    {
      break;
    }
    if (!current || !std::regex_match(line, m, event))
    {
      continue;
    }
    Event e{.d_id = {current->d_id, to_int(m[2])}, .d_label = m.str(3)};
    e.d_label.erase(e.d_label.find_last_not_of(" \t") + 1);
    if (std::regex_search(e.d_label, m, place))
    {
      e.d_line = to_int(m[2]);
      e.d_shown = m.str(1) == fileName;
    }
    if (std::regex_match(e.d_label, m, create) && e.d_shown)
    {
      started[to_int(m[1])] = *e.d_line;
    }
    e.d_access = parse_access(e.d_label);
    e.d_failedAssert = e.d_label.starts_with("ERROR");
    if (!e.d_access && !e.d_failedAssert && !std::regex_match(e.d_label, fence))
    {
      e.d_shown = false;
    }
    current->d_events.push_back(std::move(e));
  }

  // Unnamed writes where main starts a thread only store the thread's arguments.
  if (const auto main = threads.find(0); main != threads.end())
  {
    for (Event &e : main->second.d_events)
    {
      if (e.d_access && e.d_access->d_variable.empty() && std::ranges::contains(started | std::views::values, e.d_line))
      {
        e.d_shown = false;
      }
    }
  }

  std::vector<Thread> result;
  for (auto &[id, thread] : threads)
  {
    if (const auto it = started.find(id); it != started.end())
    {
      thread.d_startedLine = it->second;
    }
    result.push_back(std::move(thread));
  }
  return result;
}

std::vector<EventId> parse_event_ids(const std::string &line)
{
  static const std::regex id(R"(\((\d+), (\d+)\))");
  std::vector<EventId> ids;
  for (std::sregex_iterator it(line.begin(), line.end(), id), end; it != end; ++it)
  {
    ids.push_back({to_int((*it)[1]), to_int((*it)[2])});
  }
  return ids;
}

CheckResult unknown(std::string why) { return {.d_status = CheckResult::Status::unknown, .d_detail = std::move(why)}; }

CheckResult parse_output(const std::string &output, const std::string &fileName)
{
  const auto lines = split_lines(output);
  const auto count = find_line(lines, "Number of complete executions explored: ");
  const int executions = count ? to_int(count->d_rest) : 0;

  if (output.contains("No errors were detected."))
  {
    if (executions == 0)
    {
      return unknown("Every execution got stuck before the end, so nothing was checked.");
    }
    return {.d_status = CheckResult::Status::pass, .d_executions = executions};
  }

  const auto error = find_line(lines, "Error: ");
  if (!error)
  {
    std::vector<std::string> useful;
    for (const auto &line : lines | std::views::drop(3)) // skip the version banner
    {
      if (line.find_first_not_of(" \t\r") != std::string::npos)
      {
        useful.push_back(line);
      }
    }
    std::string why = "GenMC could not run the program:";
    const std::size_t skip = useful.size() > 8 ? useful.size() - 8 : 0;
    for (const auto &line : useful | std::views::drop(skip))
    {
      why += "\n  " + line;
    }
    return unknown(why);
  }

  CheckResult result{.d_status = CheckResult::Status::fail, .d_executions = executions};
  Failure &failure = result.d_failure;
  failure.d_error = error->d_rest;
  while (failure.d_error.ends_with('!'))
  {
    failure.d_error.pop_back();
  }
  if (const auto a = find_line(lines, "Assertion violation: ", error->d_index))
  {
    failure.d_assertion = a->d_rest;
  }
  const auto body = std::span(lines).subspan(error->d_index + 1);
  const auto first = std::ranges::find_if_not(body, &std::string::empty);
  if (first != body.end())
  {
    failure.d_culprits = parse_event_ids(*first);
  }
  failure.d_threads = parse_graph(body, fileName);
  return result;
}

} // namespace

const Event *Failure::find(EventId id) const
{
  for (const Thread &t : d_threads)
  {
    for (const Event &e : t.d_events)
    {
      if (e.d_id == id)
      {
        return &e;
      }
    }
  }
  return nullptr;
}

std::string_view mode_name(std::string_view abbreviation)
{
  static const std::map<std::string_view, std::string_view> names{{"na", "plain"},    {"rlx", "relaxed"},
                                                                  {"acq", "acquire"}, {"rel", "release"},
                                                                  {"ar", "acq_rel"},  {"sc", "seq_cst"}};
  const auto it = names.find(abbreviation);
  return it == names.end() ? abbreviation : it->second;
}

std::vector<std::string> include_dirs() { return {shim_dir(), env_or("GENMC_INCLUDE", MOCHECK_GENMC_INCLUDE)}; }

CheckResult run_genmc(std::string_view text, const std::string &originalName, const std::vector<std::string> &flags,
                      const Options &options, Model model)
{
  // GenMC opens this path itself and also passes it to a shell, so quoting it
  // is not an option.
  const std::string fileName = shell_safe_name(originalName);
  const TempDir dir;
  const fs::path file = dir.path() / fileName;
  std::ofstream(file, std::ios::binary) << text;

  const std::string genmc = env_or("GENMC", MOCHECK_GENMC);
  // In-place revisiting turns a warning about unordered writes into an error,
  // and the model detector would switch away from the model asked for.
  std::vector<std::string> argv{genmc, model == Model::rc11 ? "--rc11" : "--imm", "--disable-estimation",
                                "--disable-ipr", "--disable-mm-detector"};
  if (options.d_unroll > 0)
  {
    argv.push_back(std::format("--unroll={}", options.d_unroll));
  }
  argv.push_back("--");
  // GenMC passes the flags through a shell, so each one has to be quoted.
  for (const auto &flag : flags)
  {
    argv.push_back(shell_quote(flag));
  }
  argv.push_back(shell_quote("-I" + shim_dir()));
  argv.push_back(file.string());

  const auto run = run_process(argv, std::chrono::seconds(options.d_timeoutSeconds));
  switch (run.d_end)
  {
  case ProcessResult::End::not_started:
    return unknown(std::format("Could not start {}: {}", genmc, std::strerror(run.d_code)));
  case ProcessResult::End::timed_out:
    return unknown(std::format("GenMC did not finish in {} s. If a loop has side effects, "
                               "try --unroll=N.",
                               options.d_timeoutSeconds));
  case ProcessResult::End::signalled: return unknown("GenMC crashed on this program.");
  case ProcessResult::End::exited: break;
  }
  return parse_output(run.d_output, fileName);
}

} // namespace mocheck
