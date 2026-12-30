// Check every example against the verdict and weak lines written in it.
//
// `EXPECT: <verdict>` names the expected verdict. `WEAK` in a comment at the end
// of a line marks an operation the checker must name; no other line may be named.

#include <memory-order-checker/src/analysis.h>
#include <memory-order-checker/src/parallel.h>

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Expected {
  std::string d_verdict;
  std::set<int> d_weakLines;
};

Expected read_expected(const fs::path &path)
{
  constexpr std::string_view marker = "EXPECT: ";
  Expected expected;
  std::ifstream file(path);
  std::string line;
  for (int number = 1; std::getline(file, line); ++number)
  {
    if (const auto at = line.find(marker); at != line.npos && expected.d_verdict.empty())
    {
      const auto begin = at + marker.size();
      expected.d_verdict = line.substr(begin, line.find(' ', begin) - begin);
    }
    if (line.contains("// WEAK") || line.contains("/* WEAK"))
    {
      expected.d_weakLines.insert(number);
    }
  }
  return expected;
}

std::string list(const std::set<int> &numbers)
{
  std::string text;
  for (int n : numbers)
  {
    text += (text.empty() ? "" : ", ") + std::to_string(n);
  }
  return text.empty() ? "-" : text;
}

struct Outcome {
  bool d_ok = false;
  std::string d_line;
};

Outcome run_example(const fs::path &path)
{
  const Expected want = read_expected(path);
  const mocheck::Report report = mocheck::analyse(path, {});
  std::set<int> named;
  for (const auto &fix : report.d_fixes)
  {
    for (const auto &change : fix)
    {
      named.insert(change.d_site.d_line);
    }
  }

  // Load buffering has several equally good fixes, so its lines are not fixed.
  const bool ok = want.d_verdict == name(report.d_verdict) &&
                  (report.d_verdict == mocheck::Verdict::model_dependent || named == want.d_weakLines);
  std::string text = std::format("{} {:<28} {:<16} lines named: {}", ok ? "ok  " : "FAIL", path.filename().string(),
                                 name(report.d_verdict), list(named));
  if (!ok)
  {
    text += std::format("   EXPECTED {} {}", want.d_verdict, list(want.d_weakLines));
  }
  return {ok, text};
}

} // namespace

int main(int argc, char **argv)
{
  const fs::path dir = argc > 1 ? argv[1] : MOCHECK_EXAMPLES_DIR;
  std::vector<fs::path> files;
  for (const auto &entry : fs::directory_iterator(dir))
  {
    if (entry.path().extension() == ".c" || entry.path().extension() == ".cpp")
    {
      files.push_back(entry.path());
    }
  }
  std::ranges::sort(files);

  std::vector<Outcome> outcomes(files.size());
  mocheck::parallel_for(files.size(), 2, [&](std::size_t i) { outcomes[i] = run_example(files[i]); });
  for (const Outcome &o : outcomes)
  {
    std::println("{}", o.d_line);
  }
  const auto good = std::ranges::count_if(outcomes, &Outcome::d_ok);
  std::println("\n{} of {} examples correct", good, outcomes.size());
  return files.empty() || good != std::ssize(outcomes);
}
