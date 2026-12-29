// How the tools and tests call Clang with and without the plugin.
#pragma once
#include <two-phase-opt/tools/common.h>

inline std::string clangxx() { return getenvOr("CLANGXX", "clang++-20"); }

inline fs::path selfDir(const char *Argv0)
{
  std::error_code E;
  fs::path P = fs::read_symlink("/proc/self/exe", E);
  return (E ? fs::canonical(Argv0) : P).parent_path();
}

inline Args withPlugin(const fs::path &BinDir, const Args &Rest)
{
  std::string So = getenvOr("AIREC_SO", (BinDir / "TwoPhase.so").string());
  Args A{clangxx(), "-fplugin=" + So, "-fpass-plugin=" + So, "-fno-discard-value-names"};
  A.insert(A.end(), Rest.begin(), Rest.end());
  return A;
}

inline Args operator+(Args A, const Args &B)
{
  A.insert(A.end(), B.begin(), B.end());
  return A;
}
