// clang++-mapfold: clang++ with the plugin loaded. Both plugin flags are
// needed: the first runs the source analysis, the second the code rewrite.
//   MAPFOLD_REPORT=1  say what was folded and why other maps were left alone
//   MAPFOLD_TRUST=1   assume nobody const_casts an element (skips the proof)
//   MAPFOLD_SO        plugin to load, if not the one next to this program
//   CLANGXX           compiler to run, if not clang++-20
#include <cerrno>
#include <const-map-fold/tools/process.hpp>
#include <cstring>
#include <print>

int main(int argc, char **argv)
{
  using tools::env_or;
  std::string so = env_or("MAPFOLD_SO", (tools::own_directory() / "ConstMapFold.so").string());
  std::vector<std::string> args = {env_or("CLANGXX", "clang++-20"), "-fplugin=" + so, "-fpass-plugin=" + so};
  if (!env_or("MAPFOLD_REPORT", "").empty())
  {
    args.push_back("-fplugin-arg-constmapfold-report");
  }
  if (!env_or("MAPFOLD_TRUST", "").empty())
  {
    args.push_back("-fplugin-arg-constmapfold-trust-const");
  }
  args.insert(args.end(), argv + 1, argv + argc);
  execvp(args[0].c_str(), tools::c_argv(args).data());
  std::println(stderr, "clang++-mapfold: cannot run {}: {}", args[0], std::strerror(errno));
  return 127;
}
