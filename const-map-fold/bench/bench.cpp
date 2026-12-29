// Compiled twice: plain clang++ and with the plugin.
#include <chrono>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <maps.inc> // generated: dense16, sparse16, sparse256, sparse4096, str16, str256
#define NOINLINE __attribute__((noinline))

template <class F> void run(const char *name, F f)
{
  double best = 1e9;
  unsigned long sink = 0;
  for (int rep = 0; rep < 15; ++rep)
  {
    auto a = std::chrono::steady_clock::now();
    sink += f();
    double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - a).count() / 1000000;
    if (ns < best)
    {
      best = ns;
    }
  }
  std::printf("%s,%.2f,%lu\n", name, best, sink);
}

constexpr size_t queryCount = 1 << 14; // distinct queries, cycled to 1M lookups
#define INTS(M)                                                                                                        \
  NOINLINE unsigned long go_##M(const std::vector<int> &q)                                                             \
  {                                                                                                                    \
    unsigned long s = 0;                                                                                               \
    for (int i = 0; i < 1000000; ++i)                                                                                  \
    {                                                                                                                  \
      auto it = M.find(q[i & (queryCount - 1)]);                                                                       \
      if (it != M.end())                                                                                               \
      {                                                                                                                \
        s += it->second;                                                                                               \
      }                                                                                                                \
    }                                                                                                                  \
    return s;                                                                                                          \
  }
#define STRS(M)                                                                                                        \
  NOINLINE unsigned long go_##M(const std::vector<std::string> &q)                                                     \
  {                                                                                                                    \
    unsigned long s = 0;                                                                                               \
    for (int i = 0; i < 1000000; ++i)                                                                                  \
    {                                                                                                                  \
      auto it = M.find(q[i & (queryCount - 1)]);                                                                       \
      if (it != M.end())                                                                                               \
      {                                                                                                                \
        s += it->second;                                                                                               \
      }                                                                                                                \
    }                                                                                                                  \
    return s;                                                                                                          \
  }
INTS(dense16)
INTS(sparse16)
INTS(sparse256)
INTS(sparse4096)
STRS(str16)
STRS(str256)

NOINLINE unsigned long const_int()
{
  unsigned long s = 0;
  for (int i = 0; i < 1000000; ++i)
  {
    s += sparse256.at(SPARSE_KEY);
    asm volatile("" : "+r"(s));
  }
  return s;
}

NOINLINE unsigned long const_str()
{
  unsigned long s = 0;
  for (int i = 0; i < 1000000; ++i)
  {
    s += str256.at(STR_KEY);
    asm volatile("" : "+r"(s));
  }
  return s;
}

template <class T, class M> std::vector<T> queries(const M &m, T miss)
{
  std::vector<T> keys;
  for (auto &p : m)
  {
    keys.push_back(p.first);
  }
  std::mt19937 g(1);
  std::vector<T> q;
  for (size_t i = 0; i < queryCount; ++i)
  {
    q.push_back(g() % 10 == 0 ? miss : keys[g() % keys.size()]); // 90% hits
  }
  return q;
}

int main()
{
  run("constant int key", const_int);
  run("constant string key", const_str);
#define R(M, T, miss)                                                                                                  \
  {                                                                                                                    \
    auto q = queries<T>(M, miss);                                                                                      \
    run(#M, [&] { return go_##M(q); });                                                                                \
  }
  R(dense16, int, 77)
  R(sparse16, int, 77)
  R(sparse256, int, 77)
  R(sparse4096, int, 77)
  R(str16, std::string, "missing")
  R(str256, std::string, "missing")
}
