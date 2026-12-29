// Builds one program with and without the plugin and compares what the two print.
#pragma once
#include <two-phase-opt/tests/cases.h>
#include <two-phase-opt/tools/clang.h>

inline const fs::path Cases = fs::path(AIREC_SOURCE_DIR) / "tests/cases";
inline fs::path BinDir; // where the plugin is; set by main

struct Comparison {
  std::string Error; // empty when both versions behave the same
  std::string Log;   // the plugin's report

  int applied() const
  {
    int N = 0;
    std::istringstream In(Log);
    for (std::string L; std::getline(In, L);)
    {
      N += L.starts_with("apply: applied");
    }
    return N;
  }
};

inline Result quiet(const Args &Command, Env E = {}, int Timeout = 60)
{
  E.emplace("AIREC_REPORT", "1");
  return run(Command, {.Extra = std::move(E), .TimeoutSeconds = Timeout});
}

inline Comparison both(const fs::path &Source, const TempDir &D, const Env &E, const std::string &Level)
{
  std::string A = (D / "plain").string(), B = (D / "new").string();
  Args Flags{"-std=c++23", Level, "-w", Source.string(), "-o"};
  Result P = quiet(Args{clangxx()} + Flags + Args{A}), Q = quiet(withPlugin(BinDir, Flags + Args{B}), E);
  if (P.Code || Q.Code)
  {
    std::string Text = P.Err + Q.Err;
    return {"does not compile: " + Text.substr(Text.size() > 600 ? Text.size() - 600 : 0), ""};
  }
  Result X = quiet({A}, {}, 10), Y = quiet({B}, {}, 10);
  if (X.Out != Y.Out || X.Code != Y.Code)
  {
    return {std::format("OUTPUT CHANGED: '{}' became '{}' (exit {})", X.Out.substr(0, 80), Y.Out.substr(0, 80), Y.Code),
            Q.Err};
  }
  return {"", Q.Err};
}
