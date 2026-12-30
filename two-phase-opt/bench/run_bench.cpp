// Nanoseconds per call: plain Clang on the left, both phases on the right.
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <two-phase-opt/tools/clang.h>

static fs::path binDir;

static void must(const Args &command, const Env &e = {})
{
  Result r = run(command, {.d_extra = e});
  airec::throwRunTimeErrorIf(r.d_code != 0, [&] { return std::format("{} failed\n{}", command[0], r.d_err); });
}

static void show(const fs::path &plain, const fs::path &optimized)
{
  Result a = run({plain.string()}), b = run({optimized.string()});
  airec::throwRunTimeErrorIf(a.d_code != 0 || b.d_code != 0, "a benchmark failed");
  std::istringstream x(a.d_out), y(b.d_out);
  std::string nameA, nameB, nsA, nsB;
  while (x >> nameA >> nsA && y >> nameB >> nsB)
  {
    printf("%-24s %8s %8s\n", nameA.c_str(), nsA.c_str(), nsB.c_str());
  }
}

static int runBenchmarks(char **argv)
{
  binDir = selfDir(argv[0]);
  fs::path root = AIREC_SOURCE_DIR, answers = root / "tests/cases/functions.airec";
  TempDir t;
  const Args flags{"-std=c++23", "-O2", "-w", "-I", root.parent_path().string()}, plain = Args{clangxx()} + flags;
  const Env stored{{"AIREC_RECS", (answers / "recs.json").string()}, {"AIREC_REWRITE_DIR", answers.string()}};
  const std::string containers = (root / "bench/containers_bench.cpp").string(),
                    functions = (root / "bench/functions_bench.cpp").string();
  const Args library{"-Dmain=other_main", "-c", (root / "tests/cases/functions.cpp").string(), "-o"};
  must(plain + Args{containers, "-o", t / "a0"});
  must(withPlugin(binDir, flags + Args{containers, "-o", t / "a1"}), {{"AIREC_TRY_ALL", "1"}});
  must(plain + library + Args{t / "f0.o"});
  must(withPlugin(binDir, flags + library + Args{t / "f1.o"}), stored);
  must(plain + Args{functions, t / "f0.o", "-o", t / "b0"});
  must(plain + Args{functions, t / "f1.o", "-o", t / "b1"});
  show(t / "a0", t / "a1");
  show(t / "b0", t / "b1");
  return 0;
}

int main(int, char **argv)
{
  return airec::safeMain("run_bench", [&] { return runBenchmarks(argv); });
}
