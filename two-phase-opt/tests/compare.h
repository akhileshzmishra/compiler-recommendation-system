// Builds one program with and without the plugin and compares what the two print.
#pragma once
#include <two-phase-opt/tests/cases.h>
#include <two-phase-opt/tools/clang.h>

inline const fs::path cases = fs::path(AIREC_SOURCE_DIR) / "tests/cases";
inline fs::path binDir; // where the plugin is; set by main

struct Comparison {
  std::string d_error; // empty when both versions behave the same
  std::string d_log;   // the plugin's report

  int applied() const
  {
    int n = 0;
    std::istringstream in(d_log);
    for (std::string l; std::getline(in, l);)
    {
      n += l.starts_with("apply: applied");
    }
    return n;
  }
};

inline Result quiet(const Args &command, Env e = {}, int timeout = 60)
{
  e.emplace("AIREC_REPORT", "1");
  return run(command, {.d_extra = std::move(e), .d_timeoutSeconds = timeout});
}

inline Comparison both(const fs::path &source, const TempDir &d, const Env &e, const std::string &level)
{
  std::string a = (d / "plain").string(), b = (d / "new").string();
  Args flags{"-std=c++23", level, "-w", source.string(), "-o"};
  Result p = quiet(Args{clangxx()} + flags + Args{a}), q = quiet(withPlugin(binDir, flags + Args{b}), e);
  if (p.d_code || q.d_code)
  {
    std::string text = p.d_err + q.d_err;
    return {"does not compile: " + text.substr(text.size() > 600 ? text.size() - 600 : 0), ""};
  }
  Result x = quiet({a}, {}, 10), y = quiet({b}, {}, 10);
  if (x.d_out != y.d_out || x.d_code != y.d_code)
  {
    return {std::format("OUTPUT CHANGED: '{}' became '{}' (exit {})", x.d_out.substr(0, 80), y.d_out.substr(0, 80),
                        y.d_code),
            q.d_err};
  }
  return {"", q.d_err};
}
