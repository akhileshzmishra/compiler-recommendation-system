// Random constant maps. The generated program checks every rewritten lookup
// against an ordinary map built at run time from the same data.
//   fuzz SEED [MAPS] [COMPILER FLAGS...]      default: 40 maps, -O2
#include <algorithm>
#include <array>
#include <const-map-fold/tools/process.hpp>
#include <cstdint>
#include <exception>
#include <limits>
#include <print>
#include <random>

namespace {

std::mt19937_64 rng;

uint64_t below(uint64_t n) { return rng() % n; }

bool chance(int percent) { return below(100) < uint64_t(percent); }

template <class R> auto pick(const R &r) { return std::data(r)[below(std::size(r))]; }

using Generator = std::string (*)(); // returns a C++ expression

// Mostly small values, so that keys repeat and cluster, plus the extremes.
template <class T> T random_integer()
{
  using Limits = std::numeric_limits<T>;
  int kind = int(below(10));
  if (kind < 5)
  {
    int v = int(below(101)) - 40;
    return T(std::is_unsigned_v<T> ? std::max(v, 0) : v);
  }
  if (kind == 5)
  {
    return pick(std::array{Limits::min(), Limits::max(), T(0)});
  }
  return T(rng());
}

template <class T> std::string integer_key()
{
  T v = random_integer<T>();
  if constexpr (std::is_same_v<T, long long>)
  {
    if (v == std::numeric_limits<T>::min())
    {
      return "(-9223372036854775807ll - 1)"; // has no literal of its own
    }
  }
  return std::is_unsigned_v<T> ? std::format("{}ull", uint64_t(v)) : std::format("{}ll", int64_t(v));
}

struct KeyType {
  const char *d_name;
  Generator d_make;
};

constexpr KeyType integerTypes[] = {
    {"int", integer_key<int>},
    {"unsigned", integer_key<unsigned>},
    {"signed char", integer_key<signed char>},
    {"unsigned char", integer_key<unsigned char>},
    {"short", integer_key<short>},
    {"long long", integer_key<long long>},
    {"unsigned long long", integer_key<unsigned long long>},
};

// Lengths around the 1, 2, 4 and 8 byte chunks and the 15 byte small buffer.
std::string random_bytes()
{
  constexpr int lengths[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 15, 16, 17, 23, 24, 25, 31, 40};
  std::string s(pick(lengths), '\0');
  for (char &c : s)
  {
    c = chance(70) ? pick(std::array{'a', 'b', '\xff'}) : char(1 + below(255));
  }
  return s;
}

std::string literal(std::string_view bytes)
{
  std::string out = "\"";
  for (unsigned char c : bytes)
  {
    out += std::format("\\{:03o}", c);
  }
  return out + '"';
}

std::string join(const std::vector<std::string> &parts)
{
  std::string out;
  for (const std::string &p : parts)
  {
    out += (out.empty() ? "" : ", ") + p;
  }
  return out;
}

struct Program {
  std::string d_declarations, d_body;

  void add_map(int i)
  {
    const bool stringKey = chance(50), stringValue = chance(30);
    const KeyType type = stringKey ? KeyType{"std::string", nullptr} : pick(integerTypes);
    const std::string valueType = stringValue ? "std::string" : "int";
    const int size = pick(std::array{0, 1, 2, 3, 5, 8, 20, 63, 64, 150});

    std::vector<std::string> raw, keys; // raw: bytes of string keys
    auto newKey = [&] {
      if (!stringKey)
      {
        return std::format("({}){}", type.d_name, type.d_make());
      }
      raw.push_back(random_bytes());
      return literal(raw.back());
    };
    std::vector<std::string> entries;
    std::string inserts;
    for (int n = 0; n < size; ++n)
    {
      keys.push_back(newKey());
      std::string value = stringValue ? literal(random_bytes()) : std::to_string(int(below(2'000'001)) - 1'000'000);
      entries.push_back(std::format("{{{}, {}}}", keys.back(), value));
      inserts += std::format(" r.insert({{{}, {}}});", keys.back(), value);
    }
    std::vector<std::string> probes(keys.begin(), keys.begin() + std::min(size, 60));
    if (stringKey) // near misses: one byte shorter, longer or different
    {
      for (int n = 0; n < std::min(size, 20); ++n)
      {
        const std::string k = raw[n];
        probes.push_back(literal(k + 'a'));
        if (!k.empty())
        {
          probes.push_back(literal(k.substr(0, k.size() - 1)));
          probes.push_back(literal(k.substr(0, k.size() - 1) + '\x01'));
        }
      }
    }
    for (int n = 0; n < 30; ++n)
    {
      probes.push_back(newKey());
    }

    const std::string map = std::format("std::map<{}, {}>", type.d_name, valueType);
    d_declarations += std::format("static const {} m{} = {{{}}};\n", map, i, join(entries));
    d_declarations += std::format("NOINLINE {} r{}() {{ {} r;{} return r; }}\n", map, i, map, inserts);
    d_declarations +=
        std::format("NOINLINE void c{0}(const {1} &r, const {2} &k) {{\n"
                    "  auto it = m{0}.find(k); auto e = r.find(k);\n"
                    "  CK((it == m{0}.end()) == (e == r.end()));\n"
                    "  if (it != m{0}.end()) {{ CK(it->second == e->second); CK(it->first == k); }}\n"
                    "  CK(m{0}.count(k) == r.count(k)); CK(m{0}.contains(k) == r.contains(k));\n"
                    "  bool thrown = false;\n"
                    "  try {{ CK(m{0}.at(k) == e->second); }} catch (const std::out_of_range &) {{ thrown = true; }}\n"
                    "  CK(thrown == (e == r.end()));\n}}\n",
                    i, map, type.d_name);
    d_body += std::format("  {{ auto r = r{0}(); CK(m{0} == r); CK(m{0}.size() == r.size());\n"
                          "    for (const {1} &k : std::vector<{1}>{{{2}}}) c{0}(r, k);\n",
                          i, type.d_name, join(probes));
    for (size_t n = 0; n < probes.size(); ++n) // keys written in the source
    {
      if (n < 8 || n + 6 >= probes.size())
      {
        d_body += std::format("    CK(m{0}.count({1}) == r.count({1}));\n", i, probes[n]);
      }
    }
    d_body += "  }\n";
  }

  std::string text() const
  {
    return "#include <cstdio>\n#include <map>\n#include <stdexcept>\n#include <string>\n#include <vector>\n"
           "long bad, checks;\n#define NOINLINE __attribute__((noinline))\n"
           "#define CK(c) (++checks, (c) ? 0 : (++bad, std::printf(\"bad line %d\\n\", __LINE__)))\n" +
           d_declarations + "int main() {\n" + d_body +
           "  std::printf(\"%ld checks, %ld bad\\n\", checks, bad);\n  return bad != 0;\n}\n";
  }
};

} // namespace

int main(int argc, char **argv)
try
{
  if (argc < 2)
  {
    std::println(stderr, "usage: fuzz SEED [MAPS] [COMPILER FLAGS...]");
    return 2;
  }
  const uint64_t seed = std::stoull(argv[1]);
  const int maps = argc > 2 ? std::stoi(argv[2]) : 40;
  std::vector<std::string> flags(argv + std::min(argc, 3), argv + argc);
  if (flags.empty())
  {
    flags = {"-O2"};
  }
  rng.seed(seed);
  Program program;
  for (int i = 0; i < maps; ++i)
  {
    program.add_map(i);
  }

  tools::TempDir dir;
  const std::string source = (dir.d_path / "fuzz.cpp").string(), exe = (dir.d_path / "fuzz").string();
  std::ofstream(source) << program.text();
  setenv("MAPFOLD_REPORT", "1", 1);
  std::vector<std::string> command = {(tools::own_directory() / "clang++-mapfold").string(), "-std=c++23"};
  command.insert(command.end(), flags.begin(), flags.end());
  command.insert(command.end(), {source, "-o", exe});
  int code = tools::run(command, exe + ".stdout", exe + ".log");
  const std::string log = tools::read_file(exe + ".log");
  if (code != 0)
  {
    std::println("seed {}: compile failed\n{}", seed, log.substr(0, 3000));
    return 1;
  }
  const int folded = tools::count(log, "constant data for");
  code = tools::run({exe}, exe + ".out", exe + ".err");
  std::string shown;
  for (const std::string &f : flags)
  {
    shown += f + ' ';
  }
  std::print("seed {} {}: {}/{} maps folded, {}{}", seed, shown, folded, maps, tools::read_file(exe + ".out"),
             tools::read_file(exe + ".err").substr(0, 3000));
  if (code != 0)
  {
    std::println("program exit code {}", code);
  }
  if (folded != maps)
  {
    std::println("{}", log.substr(0, 1500));
  }
  return code != 0 || folded != maps;
}
catch (const std::exception &e)
{
  std::println(stderr, "fuzz: {}", e.what());
  return 2;
}
