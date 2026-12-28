#include "model_checker.h"

#include "process.h"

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

class TempDir {
public:
    TempDir()
    {
        std::string pattern = (fs::temp_directory_path() / "mocheck-XXXXXX").string();
        if (!mkdtemp(pattern.data()))
            throw std::system_error(errno, std::generic_category(), "mkdtemp");
        path_ = pattern;
    }
    ~TempDir()
    {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    TempDir(const TempDir &) = delete;
    TempDir &operator=(const TempDir &) = delete;
    const fs::path &path() const { return path_; }

private:
    fs::path path_;
};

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
        lines.emplace_back(part.begin(), part.end());
    return lines;
}

/// The rest of the first line that starts with `prefix`, searching from `from`.
struct PrefixedLine {
    std::size_t index;
    std::string rest;
};
std::optional<PrefixedLine> find_line(const std::vector<std::string> &lines,
                                      std::string_view prefix, std::size_t from = 0)
{
    for (std::size_t i = from; i < lines.size(); ++i)
        if (lines[i].starts_with(prefix))
            return PrefixedLine{i, lines[i].substr(prefix.size())};
    return std::nullopt;
}

std::optional<Access> parse_access(const std::string &label)
{
    static const std::regex pattern(R"(([UC]?)([RW])(na|rlx|acq|rel|ar|sc)\s+\((.*), ([^,()]*)\))"
                                    R"((?: \[(INIT|BOTTOM|\((\d+), (\d+)\))\])?(?: \S+:\d+)?)");
    std::smatch m;
    if (!std::regex_match(label, m, pattern))
        return std::nullopt;
    Access a;
    a.is_rmw = m.length(1) > 0;
    a.is_read = m.str(2) == "R";
    a.order = mode_name(m.str(3));
    a.variable = m.str(4);
    while (a.variable.ends_with('.')) // GenMC prints the wrapped member as "name."
        a.variable.pop_back();
    a.value = m.str(5);
    if (m.str(6) == "INIT") {
        a.from = Access::From::initial_value;
    } else if (m.str(6) == "BOTTOM") {
        a.from = Access::From::uninitialised;
    } else if (m[6].matched) {
        a.from = Access::From::event;
        a.source = {to_int(m[7]), to_int(m[8])};
    }
    return a;
}

/// Turn GenMC's error graph into per-thread lists of events.
std::vector<Thread> parse_graph(std::span<const std::string> lines, const std::string &file_name)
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
    for (const std::string &line : lines) {
        if (std::regex_match(line, m, header)) {
            const int id = to_int(m[1]);
            current = &threads[id];
            current->id = id;
            continue;
        }
        if (line.starts_with("Coherence"))
            break;
        if (!current || !std::regex_match(line, m, event))
            continue;
        Event e{.id = {current->id, to_int(m[2])}, .label = m.str(3)};
        e.label.erase(e.label.find_last_not_of(" \t") + 1);
        if (std::regex_search(e.label, m, place)) {
            e.line = to_int(m[2]);
            e.shown = m.str(1) == file_name;
        }
        if (std::regex_match(e.label, m, create) && e.shown)
            started[to_int(m[1])] = *e.line;
        e.access = parse_access(e.label);
        e.failed_assert = e.label.starts_with("ERROR");
        if (!e.access && !e.failed_assert && !std::regex_match(e.label, fence))
            e.shown = false;
        current->events.push_back(std::move(e));
    }

    // Unnamed writes where main starts a thread only store the thread's arguments.
    if (const auto main = threads.find(0); main != threads.end())
        for (Event &e : main->second.events)
            if (e.access && e.access->variable.empty() &&
                std::ranges::contains(started | std::views::values, e.line))
                e.shown = false;

    std::vector<Thread> result;
    for (auto &[id, thread] : threads) {
        if (const auto it = started.find(id); it != started.end())
            thread.started_line = it->second;
        result.push_back(std::move(thread));
    }
    return result;
}

std::vector<EventId> parse_event_ids(const std::string &line)
{
    static const std::regex id(R"(\((\d+), (\d+)\))");
    std::vector<EventId> ids;
    for (std::sregex_iterator it(line.begin(), line.end(), id), end; it != end; ++it)
        ids.push_back({to_int((*it)[1]), to_int((*it)[2])});
    return ids;
}

CheckResult unknown(std::string why)
{
    return {.status = CheckResult::Status::unknown, .detail = std::move(why)};
}

CheckResult parse_output(const std::string &output, const std::string &file_name)
{
    const auto lines = split_lines(output);
    const auto count = find_line(lines, "Number of complete executions explored: ");
    const int executions = count ? to_int(count->rest) : 0;

    if (output.contains("No errors were detected.")) {
        if (executions == 0)
            return unknown("Every execution got stuck before the end, so nothing was checked.");
        return {.status = CheckResult::Status::pass, .executions = executions};
    }

    const auto error = find_line(lines, "Error: ");
    if (!error) {
        std::vector<std::string> useful;
        for (const auto &line : lines | std::views::drop(3)) // skip the version banner
            if (line.find_first_not_of(" \t\r") != std::string::npos)
                useful.push_back(line);
        std::string why = "GenMC could not run the program:";
        const std::size_t skip = useful.size() > 8 ? useful.size() - 8 : 0;
        for (const auto &line : useful | std::views::drop(skip))
            why += "\n  " + line;
        return unknown(why);
    }

    CheckResult result{.status = CheckResult::Status::fail, .executions = executions};
    Failure &failure = result.failure;
    failure.error = error->rest;
    while (failure.error.ends_with('!'))
        failure.error.pop_back();
    if (const auto a = find_line(lines, "Assertion violation: ", error->index))
        failure.assertion = a->rest;
    const auto body = std::span(lines).subspan(error->index + 1);
    const auto first = std::ranges::find_if_not(body, &std::string::empty);
    if (first != body.end())
        failure.culprits = parse_event_ids(*first);
    failure.threads = parse_graph(body, file_name);
    return result;
}

} // namespace

const Event *Failure::find(EventId id) const
{
    for (const Thread &t : threads)
        for (const Event &e : t.events)
            if (e.id == id)
                return &e;
    return nullptr;
}

std::string_view mode_name(std::string_view abbreviation)
{
    static const std::map<std::string_view, std::string_view> names{
        {"na", "plain"},    {"rlx", "relaxed"}, {"acq", "acquire"},
        {"rel", "release"}, {"ar", "acq_rel"},  {"sc", "seq_cst"}};
    const auto it = names.find(abbreviation);
    return it == names.end() ? abbreviation : it->second;
}

std::vector<std::string> include_dirs()
{
    return {shim_dir(), env_or("GENMC_INCLUDE", MOCHECK_GENMC_INCLUDE)};
}

CheckResult run_genmc(std::string_view text, const std::string &original_name,
                      const std::vector<std::string> &flags, const Options &options, Model model)
{
    // GenMC opens this path itself and also passes it to a shell, so quoting it
    // is not an option.
    const std::string file_name = shell_safe_name(original_name);
    const TempDir dir;
    const fs::path file = dir.path() / file_name;
    std::ofstream(file, std::ios::binary) << text;

    const std::string genmc = env_or("GENMC", MOCHECK_GENMC);
    // In-place revisiting turns a warning about unordered writes into an error,
    // and the model detector would switch away from the model asked for.
    std::vector<std::string> argv{genmc, model == Model::rc11 ? "--rc11" : "--imm",
                                  "--disable-estimation", "--disable-ipr",
                                  "--disable-mm-detector"};
    if (options.unroll > 0)
        argv.push_back(std::format("--unroll={}", options.unroll));
    argv.push_back("--");
    // GenMC passes the flags through a shell, so each one has to be quoted.
    for (const auto &flag : flags)
        argv.push_back(shell_quote(flag));
    argv.push_back(shell_quote("-I" + shim_dir()));
    argv.push_back(file.string());

    const auto run = run_process(argv, std::chrono::seconds(options.timeout_seconds));
    switch (run.end) {
    case ProcessResult::End::not_started:
        return unknown(std::format("Could not start {}: {}", genmc, std::strerror(run.code)));
    case ProcessResult::End::timed_out:
        return unknown(std::format("GenMC did not finish in {} s. If a loop has side effects, "
                                   "try --unroll=N.",
                                   options.timeout_seconds));
    case ProcessResult::End::signalled: return unknown("GenMC crashed on this program.");
    case ProcessResult::End::exited: break;
    }
    return parse_output(run.output, file_name);
}

} // namespace mocheck
