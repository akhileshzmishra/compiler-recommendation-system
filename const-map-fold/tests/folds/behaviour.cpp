// Every map here should be folded (EXPECT-FOLDS below); output must match plain clang++.
// EXPECT-FOLDS: 18
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
using std::cout;
#define NOINLINE __attribute__((noinline))

static const std::map<int, int> ints = {{5, 50}, {-3, -30}, {5, 999}, {INT32_MIN, 1}, {INT32_MAX, 2}, {0, 0}};
const std::map<unsigned, const char *> uns = {{4000000000u, "big"}, {1u, "one"}, {7u, nullptr}};
const std::map<unsigned char, double> bytesm = {{200, 2.5}, {'a', -0.0}, {0, 1e300}};
const std::map<signed char, float> sbytes = {{-1, 1.5f}, {1, 2.5f}, {-128, 0.1f}};
const std::map<bool, int> bools = {{true, 1}, {false, 2}};
const std::map<long long, bool> longs = {{1LL << 40, true}, {-(1LL << 40), false}, {3, true}};
enum class Color { Red = 3, Green = 1, Blue = 2 };
const std::map<Color, std::string> colors = {{Color::Red, "red"}, {Color::Green, "a green that is longer than fifteen"}, {Color::Blue, ""}};
enum Old { A = -5, B = 5 };
const std::map<Old, short> olds = {{A, 1}, {B, 2}};
const std::map<std::string, std::string> strs = {{"", "empty"}, {"k", "v"}, {"kk", "vv"}, {"exactly15chars!", "x"}, {"exactly16chars!!", "y"}, {"\xff\xfe", "hi"}, {"k", "dup"}, {"nul\0cut", "nc"}};
const std::map<std::string, int> strints = {{std::string("alpha"), 1}, {"beta", 2}, {"gamma", 'c'}};
const std::map<int, int> empty;
const std::map<int, int> empty2 = {};
constexpr int sq(int x) { return x * x; }
const int K = 11;
const std::map<int, int> computed = {{sq(3), sq(4)}, {K, K * 2}, std::make_pair(1, 2), {sizeof(int), 'x'}};
namespace { const std::map<int, std::string> anon = std::map<int, std::string>{{1, "uno"}, {2, "dos"}}; }
const std::map<char, int> one = {{'q', 9}};
const std::map<int, int> three = {{1, 1}, {2, 2}, {3, 3}};
const std::map<unsigned short, std::string> shorts{{65535, "max"}, {0, "zero"}};

template <class M, class T> NOINLINE void probe(const char *n, const M &m, std::vector<T> keys) {
  cout << n << ' ' << m.size() << ':';
  for (const auto &k : keys) {
    auto it = m.find(k);
    cout << ' ' << (it == m.end() ? 0 : 1) << m.count(k) << std::distance(m.begin(), m.lower_bound(k));
  }
  cout << '\n';
}
// Uses the map directly, so the lookups are rewritten.
#define DIRECT(m, KEYT, ...)                                                    \
  do {                                                                         \
    cout << #m << " size " << m.size() << (m.empty() ? " empty" : "") << "\n"; \
    for (KEYT k : std::vector<KEYT> __VA_ARGS__) {                             \
      auto it = m.find(k);                                                     \
      cout << "  " << m.count(k) << (it != m.end());                           \
      if (it != m.end()) cout << " v=" << it->second;                          \
      try { const auto &r = m.at(k); cout << " at=" << r; }                    \
      catch (const std::out_of_range &e) { cout << " throw " << e.what(); }    \
      auto lo = m.lower_bound(k), hi = m.upper_bound(k);                       \
      cout << ' ' << (lo == it) << (lo == hi) << '\n';                         \
    }                                                                          \
    for (const auto &p : m) cout << "  [" << +0 << p.second << "]";            \
    for (auto i = m.rbegin(); i != m.rend(); ++i) cout << " <" << i->second << ">"; \
    cout << '\n';                                                              \
  } while (0)

struct Tmpl { template <class T> static int get(T k) { return ints.count(k) ? ints.at(k) : -7; } };
NOINLINE int local_static(int k) {
  static const std::map<int, int> t = {{1, 10}, {2, 20}, {3, 30}};
  auto it = t.find(k);
  return it == t.end() ? -1 : it->second;
}
int user_fn(const int &r, const std::map<int, int> &m) { return r + (int)m.size(); }
struct Early { int v; Early() { v = local_static(2); } } early;

int main() {
  DIRECT(ints, int, ({5, -3, 0, 6, INT32_MIN, INT32_MAX}));
  for (unsigned k : {4000000000u, 1u, 7u, 2u}) { auto it = uns.find(k); cout << (it == uns.end() ? "none" : it->second ? it->second : "null") << '\n'; }
  DIRECT(bytesm, unsigned char, ({200, 'a', 0, 1}));
  DIRECT(sbytes, signed char, ({-1, 1, -128, 0}));
  DIRECT(bools, bool, ({true, false}));
  DIRECT(longs, long long, ({1LL << 40, -(1LL << 40), 3, 4}));
  DIRECT(colors, Color, ({Color::Red, Color::Green, Color::Blue, Color(9)}));
  DIRECT(olds, Old, ({A, B, Old(0)}));
  DIRECT(strs, std::string, ({"", "k", "kk", "kj", "exactly15chars!", "exactly16chars!!", "exactly16chars!?", "\xff\xfe", "nul", std::string("k\0", 2)}));
  DIRECT(strints, std::string, ({"alpha", "beta", "gamma", "delta", "alphA"}));
  DIRECT(empty, int, ({0, 1}));
  cout << empty2.size() << empty2.count(3) << (empty2.begin() == empty2.end()) << '\n';
  DIRECT(computed, int, ({9, 11, 1, 4, 10}));
  DIRECT(anon, int, ({1, 2, 3}));
  DIRECT(one, char, ({'q', 'r'}));
  DIRECT(three, int, ({0, 1, 2, 3, 4}));
  DIRECT(shorts, unsigned short, ({65535, 0, 1}));
  cout << strs.at("k") << strs.at("exactly16chars!!") << strs.count("zz") << strs.find("")->second << '\n';
  cout << Tmpl::get(5) << Tmpl::get(77L) << local_static(1) << local_static(9) << early.v << '\n';
  cout << user_fn(three.at(2), three) << '\n';

  // Copies must be ordinary, modifiable maps (needs a valid red-black tree).
  auto copy = ints;
  for (int i = 0; i < 200; ++i) copy[i * 7] = i;
  for (int i = 0; i < 200; i += 2) copy.erase(i * 7);
  copy.erase(-3);
  long h = 0; for (auto &p : copy) h = h * 31 + p.first * 3 + p.second;
  cout << copy.size() << ' ' << h << '\n';
  auto sc = strs; sc["new"] = "n"; sc.erase("kk"); sc.at("k") += " changed and made much longer";
  for (auto &p : sc) cout << p.first << '=' << p.second << ';';
  std::string s = strs.at("exactly16chars!!"); s += "tail"; cout << s << strs.at("exactly16chars!!") << '\n';
  int sum = 0;
  std::for_each(three.begin(), three.end(), [&](const auto &p) { sum += p.first * p.second; });
  for (const auto &[k, v] : three) sum += k + v;
  cout << sum << (three == three) << '\n';
  std::vector<std::string> out; out.push_back(anon.at(1)); cout << out[0] << anon.at(2).size() << '\n';
  int cap = 0; auto lam = [&] { cap = three.at(3); }; lam(); cout << cap << "\n";
}
