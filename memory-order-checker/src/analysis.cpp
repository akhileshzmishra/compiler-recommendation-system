#include "analysis.h"

#include "fix_search.h"

#include <format>
#include <utility>

namespace mocheck {

std::string_view name(Verdict verdict)
{
    switch (verdict) {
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
        return {};
    return {"-std=c++17", "-fno-sized-deallocation"};
}

Report analyse(const std::filesystem::path &path, const Options &options)
{
    using Status = CheckResult::Status;
    Report report{.file = path.string()};
    const auto finish = [&](Verdict verdict, std::string reason) {
        report.verdict = verdict;
        report.reason = std::move(reason);
        return report;
    };

    std::vector<std::string> flags = default_flags(path);
    flags.insert(flags.end(), options.compiler_flags.begin(), options.compiler_flags.end());
    flags.insert(flags.end(), {"-iquote", std::filesystem::absolute(path).parent_path()});

    const auto source = find_sites(path, flags);
    if (!source)
        return finish(Verdict::inconclusive,
                      "Clang could not compile the program:\n" + source.error());

    if (options.weak_cas)
        flags.push_back("-DMOCHECK_WEAK_CAS");
    else if (source->text.contains("compare_exchange_weak"))
        report.notes.push_back("Weak compare-exchanges were checked as strong ones, so spurious "
                               "failures are not covered. Use --weak-cas to include them.");
    if (options.unroll > 0)
        report.notes.push_back(
            std::format("Loops were cut off after {} iterations.", options.unroll));

    const std::string file_name = path.filename();
    const auto check = [&](const std::string &text, Model model) {
        return run_genmc(text, file_name, flags, options, model);
    };
    /// Fills in report.fixes. Returns false if the search got no answer.
    const auto search = [&](Model model) {
        FixSearch fix_search(*source, [&](const std::string &text) { return check(text, model); });
        const auto changes = fix_search.run();
        if (!changes)
            return false;
        for (const Change &change : *changes) {
            Fix &fix = report.fixes.emplace_back();
            for (const auto &[index, order] : change)
                fix.push_back({source->sites[index], order});
        }
        if (!changes->empty() && fix_search.had_unknown())
            report.notes.push_back("GenMC gave no answer for some of the stronger orders tried, "
                                   "so the changes listed work but may be more than is needed.");
        return true;
    };

    CheckResult first = check(source->text, Model::rc11);
    if (first.status == Status::unknown)
        return finish(Verdict::inconclusive, first.detail);

    if (first.status == Status::pass) {
        CheckResult weaker = check(source->text, Model::imm);
        if (weaker.status == Status::fail) {
            report.failure = std::move(weaker.failure);
            search(Model::imm);
            return finish(Verdict::model_dependent,
                          "No failure under RC11, but one under the weaker IMM model. RC11 "
                          "forbids load buffering, which ISO C++ allows.");
        }
        if (weaker.status == Status::unknown)
            report.notes.push_back("The second check under IMM did not finish, so load buffering "
                                   "was not ruled out.");
        return finish(Verdict::safe, std::format("All {} distinct complete executions pass.",
                                                 first.executions));
    }

    report.failure = std::move(first.failure);
    if (!search(Model::rc11))
        return finish(Verdict::cause_unknown,
                      "The failure below is real, but GenMC gave no answer for the strongest "
                      "memory orders, so the cause was not found.");
    if (report.fixes.empty())
        return finish(Verdict::other_bug,
                      "The program still fails with every written memory order at its strongest, "
                      "so a weak order is not the only cause.");
    return finish(Verdict::too_weak, "Stronger memory orders remove the failure.");
}

} // namespace mocheck
