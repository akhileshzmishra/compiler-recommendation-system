// Nanoseconds per call: plain Clang on the left, both phases on the right.
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <two-phase-opt/tools/clang.h>

static fs::path BinDir;

static void must(const Args &Command, const Env &E = {})
{
  Result R = run(Command, {.Extra = E});
  airec::throwRunTimeErrorIf(R.Code != 0, [&] { return std::format("{} failed\n{}", Command[0], R.Err); });
}

static void show(const fs::path &Plain, const fs::path &New)
{
  Result A = run({Plain.string()}), B = run({New.string()});
  airec::throwRunTimeErrorIf(A.Code != 0 || B.Code != 0, "a benchmark failed");
  std::istringstream X(A.Out), Y(B.Out);
  std::string NameA, NameB, NsA, NsB;
  while (X >> NameA >> NsA && Y >> NameB >> NsB)
  {
    printf("%-24s %8s %8s\n", NameA.c_str(), NsA.c_str(), NsB.c_str());
  }
}

static int runBenchmarks(char **Argv)
{
  BinDir = selfDir(Argv[0]);
  fs::path Root = AIREC_SOURCE_DIR, Answers = Root / "tests/cases/functions.airec";
  TempDir T;
  const Args Flags{"-std=c++23", "-O2", "-w", "-I", Root.parent_path().string()}, Plain = Args{clangxx()} + Flags;
  const Env Stored{{"AIREC_RECS", (Answers / "recs.json").string()}, {"AIREC_REWRITE_DIR", Answers.string()}};
  const std::string Containers = (Root / "bench/containers_bench.cpp").string(),
                    Functions = (Root / "bench/functions_bench.cpp").string();
  const Args Library{"-Dmain=other_main", "-c", (Root / "tests/cases/functions.cpp").string(), "-o"};
  must(Plain + Args{Containers, "-o", T / "a0"});
  must(withPlugin(BinDir, Flags + Args{Containers, "-o", T / "a1"}), {{"AIREC_TRY_ALL", "1"}});
  must(Plain + Library + Args{T / "f0.o"});
  must(withPlugin(BinDir, Flags + Library + Args{T / "f1.o"}), Stored);
  must(Plain + Args{Functions, T / "f0.o", "-o", T / "b0"});
  must(Plain + Args{Functions, T / "f1.o", "-o", T / "b1"});
  show(T / "a0", T / "a1");
  show(T / "b0", T / "b1");
  return 0;
}

int main(int, char **Argv)
{
  return airec::safeMain("run_bench", [&] { return runBenchmarks(Argv); });
}
