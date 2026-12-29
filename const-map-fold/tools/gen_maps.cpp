// Writes the maps used by bench/bench.cpp to standard output. The seed is
// fixed, so the output is always the same.
#include <cstdint>
#include <format>
#include <iterator>
#include <print>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::mt19937_64 rng(7);

uint64_t below(uint64_t n) { return rng() % n; }

template <class Keys, class Show>
void print_map(std::string_view key_type, std::string_view name, const Keys &keys, Show show)
{
  std::print("const std::map<{}, int> {} = {{", key_type, name);
  for (const char *separator = ""; const auto &k : keys)
  {
    std::print("{}{{{}, {}}}", separator, show(k), below(1'000'000));
    separator = ", ";
  }
  std::println("}};");
}

std::string show_int(int k) { return std::format("int({}LL)", k); }

std::string show_string(const std::string &k) { return '"' + k + '"'; }

std::vector<int> scattered(size_t n)
{
  std::set<int> seen;
  std::vector<int> keys;
  while (keys.size() < n)
  {
    if (int k = int(uint32_t(rng())); seen.insert(k).second)
    {
      keys.push_back(k);
    }
  }
  return keys;
}

std::set<std::string> names(size_t n)
{
  constexpr std::string_view letters = "abcdefghijklmnop_";
  std::set<std::string> keys;
  while (keys.size() < n)
  {
    std::string k(3 + below(18), ' '); // 3 to 20 characters
    for (char &c : k)
    {
      c = letters[below(letters.size())];
    }
    keys.insert(k);
  }
  return keys;
}

} // namespace

int main()
{
  std::vector<int> dense(16);
  for (int i = 0; i < 16; ++i)
  {
    dense[i] = i;
  }
  print_map("int", "dense16", dense, show_int);
  print_map("int", "sparse16", scattered(16), show_int);
  const std::vector<int> ints = scattered(256);
  print_map("int", "sparse256", ints, show_int);
  print_map("int", "sparse4096", scattered(4096), show_int);
  print_map("std::string", "str16", names(16), show_string);
  const std::set<std::string> strings = names(256);
  print_map("std::string", "str256", strings, show_string);
  std::println("#define SPARSE_KEY {}", show_int(ints[9]));
  std::println("#define STR_KEY {}", show_string(*std::next(strings.begin(), 9)));
}
