// clang++ with both phases loaded. See README.md for the AIREC_* variables.
#include <two-phase-opt/tools/clang.h>

int main(int argc, char **argv)
{
  Args a = withPlugin(selfDir(argv[0]), Args(argv + 1, argv + argc));
  std::vector<char *> p;
  for (auto &s : a)
  {
    p.push_back(s.data());
  }
  p.push_back(nullptr);
  execvp(p[0], p.data());
  fprintf(stderr, "cannot run %s: %s\n", p[0], strerror(errno));
  return 127;
}
