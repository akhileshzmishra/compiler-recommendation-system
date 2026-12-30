// How the tools and tests call Clang with and without the plugin.
#pragma once
#include <two-phase-opt/tools/common.h>

inline std::string clangxx() { return getenvOr("CLANGXX", "clang++-20"); }

inline fs::path selfDir(const char *argv0)
{
  std::error_code e;
  fs::path p = fs::read_symlink("/proc/self/exe", e);
  return (e ? fs::canonical(argv0) : p).parent_path();
}

inline Args withPlugin(const fs::path &binDir, const Args &rest)
{
  std::string so = getenvOr("AIREC_SO", (binDir / "TwoPhase.so").string());
  Args a{clangxx(), "-fplugin=" + so, "-fpass-plugin=" + so, "-fno-discard-value-names"};
  a.insert(a.end(), rest.begin(), rest.end());
  return a;
}

inline Args operator+(Args a, const Args &b)
{
  a.insert(a.end(), b.begin(), b.end());
  return a;
}
