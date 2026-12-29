// clang++ with both phases loaded. See README.md for the AIREC_* variables.
#include <two-phase-opt/tools/clang.h>

int main(int Argc, char **Argv)
{
  Args A = withPlugin(selfDir(Argv[0]), Args(Argv + 1, Argv + Argc));
  std::vector<char *> P;
  for (auto &S : A)
  {
    P.push_back(S.data());
  }
  P.push_back(nullptr);
  execvp(P[0], P.data());
  fprintf(stderr, "cannot run %s: %s\n", P[0], strerror(errno));
  return 127;
}
