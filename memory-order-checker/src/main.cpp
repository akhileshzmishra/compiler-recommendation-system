// Report whether the memory orders in a small C or C++ program are too weak.
//
// The program is model checked with GenMC. If an execution fails, the checker
// strengthens the memory orders written in the source until every execution
// passes, and reports the smallest change it found as the operations that are
// too weak.

#include <memory-order-checker/src/analysis.h>
#include <memory-order-checker/src/report.h>

#include <llvm/ADT/SmallVector.h>
#include <llvm/Support/Allocator.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/StringSaver.h>

#include <algorithm>
#include <print>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace cl = llvm::cl;

constexpr int usageError = 64; // apart from the verdicts, which use 0 to 5

cl::OptionCategory category("mocheck options");
cl::list<std::string> files(cl::Positional, cl::OneOrMore, cl::cat(category),
                            cl::desc("<C or C++ files, each with its own main()>"));
cl::opt<int> unroll("unroll", cl::value_desc("N"), cl::init(0), cl::cat(category),
                    cl::desc("Run each loop at most N times"));
cl::opt<bool> weakCas("weak-cas", cl::cat(category),
                      cl::desc("Model spurious failures of weak compare-exchange "
                               "(may not finish)"));
cl::opt<int> timeout("timeout", cl::value_desc("seconds"), cl::init(60), cl::cat(category),
                     cl::desc("Time allowed for each GenMC run (default: 60)"));
cl::opt<std::string> cflags("cflags", cl::value_desc("flags"), cl::cat(category),
                            cl::desc("Extra compiler flags, as one string"));
cl::opt<bool> json("json", cl::cat(category), cl::desc("Print machine-readable output"));

std::vector<std::string> split_flags(const std::string &text)
{
  llvm::BumpPtrAllocator allocator;
  llvm::StringSaver saver(allocator);
  llvm::SmallVector<const char *> parts;
  cl::TokenizeGNUCommandLine(text, saver, parts);
  return {parts.begin(), parts.end()};
}

} // namespace

int main(int argc, char **argv)
{
  cl::HideUnrelatedOptions(category);
  std::string errors;
  llvm::raw_string_ostream errorStream(errors);
  if (!cl::ParseCommandLineOptions(argc, argv, "Find memory orders that are too weak\n", &errorStream))
  {
    std::print(stderr, "{}", errors);
    return usageError;
  }
  if (unroll < 0 || timeout <= 0)
  {
    std::println(stderr, "mocheck: --unroll and --timeout must be positive");
    return usageError;
  }

  const mocheck::Options options{
      .d_unroll = unroll, .d_timeoutSeconds = timeout, .d_weakCas = weakCas, .d_compilerFlags = split_flags(cflags)};
  std::vector<mocheck::Report> reports;
  int exitCode = 0;
  for (const std::string &file : files)
  {
    reports.push_back(mocheck::analyse(file, options));
    exitCode = std::max(exitCode, std::to_underlying(reports.back().d_verdict));
    if (json)
    {
      continue;
    }
    if (reports.size() > 1)
    {
      std::println("\n{:-<72}", "");
    }
    std::print("{}", mocheck::to_text(reports.back()));
  }
  if (json)
  {
    std::print("{}", mocheck::to_json(reports));
  }
  return exitCode;
}
