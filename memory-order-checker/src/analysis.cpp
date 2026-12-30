#include <memory-order-checker/src/analysis.h>

#include <memory-order-checker/src/fix_search.h>

#include <format>
#include <utility>

namespace mocheck {

std::string_view name(Verdict verdict)
{
  switch (verdict)
  {
  case Verdict::safe: return "SAFE";
  case Verdict::too_weak: return "TOO_WEAK";
  case Verdict::other_bug: return "OTHER_BUG";
  case Verdict::cause_unknown: return "CAUSE_UNKNOWN";
  case Verdict::model_dependent: return "MODEL_DEPENDENT";
  case Verdict::inconclusive: return "INCONCLUSIVE";
  }
  std::unreachable();
}

std::vector<std::string> default_flags(const std::filesystem::path &path)
{
  if (path.extension() == ".c")
  {
    return {};
  }
  return {"-std=c++17", "-fno-sized-deallocation"};
}

Report analyse(const std::filesystem::path &path, const Options &options)
{
  using Status = CheckResult::Status;
  Report report{.d_file = path.string()};
  const auto finish = [&](Verdict verdict, std::string reason) {
    report.d_verdict = verdict;
    report.d_reason = std::move(reason);
    return report;
  };

  std::vector<std::string> flags = default_flags(path);
  flags.insert(flags.end(), options.d_compilerFlags.begin(), options.d_compilerFlags.end());
  flags.insert(flags.end(), {"-iquote", std::filesystem::absolute(path).parent_path()});

  const auto source = find_sites(path, flags);
  if (!source)
  {
    return finish(Verdict::inconclusive, "Clang could not compile the program:\n" + source.error());
  }

  if (options.d_weakCas)
  {
    flags.push_back("-DMOCHECK_WEAK_CAS");
  }
  else if (source->d_text.contains("compare_exchange_weak"))
  {
    report.d_notes.push_back("Weak compare-exchanges were checked as strong ones, so spurious "
                             "failures are not covered. Use --weak-cas to include them.");
  }
  if (options.d_unroll > 0)
  {
    report.d_notes.push_back(std::format("Loops were cut off after {} iterations.", options.d_unroll));
  }

  const std::string fileName = path.filename();
  const auto check = [&](const std::string &text, Model model) {
    return run_genmc(text, fileName, flags, options, model);
  };
  /// Fills in report.d_fixes. Returns false if the search got no answer.
  const auto search = [&](Model model) {
    FixSearch fixSearch(*source, [&](const std::string &text) { return check(text, model); });
    const auto changes = fixSearch.run();
    if (!changes)
    {
      return false;
    }
    for (const Change &change : *changes)
    {
      Fix &fix = report.d_fixes.emplace_back();
      for (const auto &[index, order] : change)
      {
        fix.push_back({source->d_sites[index], order});
      }
    }
    if (!changes->empty() && fixSearch.had_unknown())
    {
      report.d_notes.push_back("GenMC gave no answer for some of the stronger orders tried, "
                               "so the changes listed work but may be more than is needed.");
    }
    return true;
  };

  CheckResult first = check(source->d_text, Model::rc11);
  if (first.d_status == Status::unknown)
  {
    return finish(Verdict::inconclusive, first.d_detail);
  }

  if (first.d_status == Status::pass)
  {
    CheckResult weaker = check(source->d_text, Model::imm);
    if (weaker.d_status == Status::fail)
    {
      report.d_failure = std::move(weaker.d_failure);
      search(Model::imm);
      return finish(Verdict::model_dependent, "No failure under RC11, but one under the weaker IMM model. RC11 "
                                              "forbids load buffering, which ISO C++ allows.");
    }
    if (weaker.d_status == Status::unknown)
    {
      report.d_notes.push_back("The second check under IMM did not finish, so load buffering "
                               "was not ruled out.");
    }
    return finish(Verdict::safe, std::format("All {} distinct complete executions pass.", first.d_executions));
  }

  report.d_failure = std::move(first.d_failure);
  if (!search(Model::rc11))
  {
    return finish(Verdict::cause_unknown, "The failure below is real, but GenMC gave no answer for the strongest "
                                          "memory orders, so the cause was not found.");
  }
  if (report.d_fixes.empty())
  {
    return finish(Verdict::other_bug, "The program still fails with every written memory order at its strongest, "
                                      "so a weak order is not the only cause.");
  }
  return finish(Verdict::too_weak, "Stronger memory orders remove the failure.");
}

} // namespace mocheck
