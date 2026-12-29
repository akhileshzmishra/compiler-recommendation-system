// Prints nanoseconds per call for each function in the two test files.
#define main other_main
#include <two-phase-opt/tests/cases/containers.cpp>
#undef main
#include <algorithm>
#include <chrono>

template <class F> void t(const char *n, F f)
{
  double best = 1e9;
  for (int r = 0; r < 15; r++)
  {
    auto a = std::chrono::steady_clock::now();
    unsigned s = 0;
    for (unsigned i = 0; i < 200000; i++)
    {
      s += f(i);
      asm volatile("" : "+r"(s)::"memory");
    }
    std::chrono::duration<double, std::nano> d = std::chrono::steady_clock::now() - a;
    best = std::min(best, d.count() / 200000);
  }
  printf("%s %.2f\n", n, best);
}

int main()
{
#define T(f) t(#f, [](unsigned) { return f(); });
  T(f_vector)
  T(f_hash)
  T(f_map)
  T(f_set)
  T(f_string)
  T(f_nested)
  T(f_list)
  t("f_runtime", [](unsigned i) { return f_runtime(i % 40); });
}
