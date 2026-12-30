// Two random tests. fuzz_tests [count] [seed]
//   answers:    damages correct rewrite answers at random. Whatever the checker
//               accepts must still print the same results.
//   containers: random contents, types and lookups, frozen and compared.
#include <random>
#include <regex>
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tests/compare.h>

struct Random {
  std::mt19937_64 d_g;

  explicit Random(uint64_t seed) : d_g(seed) {}

  int below(int n) { return int(d_g() % uint64_t(n)); }

  int between(int lo, int hi) { return lo + below(hi - lo); } // hi is not included

  template <class T> const T &pick(const std::vector<T> &v) { return v[below(int(v.size()))]; }

  std::string pick(std::initializer_list<const char *> v) { return v.begin()[below(int(v.size()))]; }
};

// Replaces group 1 of one random match.
template <class F> static void replaceOne(std::string &text, const char *pattern, F with, Random &r)
{
  std::regex re(pattern);
  std::vector<std::smatch> all(std::sregex_iterator(text.begin(), text.end(), re), {});
  if (all.empty())
  {
    return;
  }
  const std::smatch &m = r.pick(all);
  size_t at = m.position(1), length = m.length(1);
  std::string rewritten = with(m[1].str());
  text.replace(at, length, rewritten);
}

static std::string damage(std::string t, Random &r)
{
  for (int n = r.below(3) == 0 ? 2 : 1; n--;)
  {
    switch (r.below(5))
    {
    case 0:
      replaceOne(
          t, "= (add|sub|xor|or|and|lshr|shl|ashr)(?= i32)",
          [&](const std::string &) {
            return r.pick({"add", "sub", "xor", "or", "and", "lshr", "shl", "ashr", "mul", "add nsw", "sub nuw",
                           "shl nuw", "lshr exact", "or disjoint"});
          },
          r);
      break;
    case 1:
      replaceOne(
          t, ", (\\d+)(?=\n)",
          [&](const std::string &old) {
            return std::to_string(std::stoll(old) + r.pick(std::vector<int>{-1, 1, 2, 16}));
          },
          r);
      break;
    case 2: replaceOne(t, "i1 (true|false)", [&](const std::string &) { return r.pick({"true", "false"}); }, r); break;
    case 3:
      replaceOne(
          t, "icmp (\\w+)",
          [&](const std::string &) { return r.pick({"ult", "ule", "ugt", "uge", "slt", "sgt", "eq", "ne"}); }, r);
      break;
    case 4: {
      std::regex re("(%\\w+) =");
      std::vector<std::string> names;
      for (std::sregex_iterator i(t.begin(), t.end(), re), e; i != e; ++i)
      {
        names.push_back((*i)[1]);
      }
      if (!names.empty())
      {
        replaceOne(t, "ret i32 (%\\w+)", [&](const std::string &) { return r.pick(names); }, r);
      }
    }
    }
  }
  return t;
}

static Comparison answers(uint64_t seed)
{
  static const fs::path stored = cases / "functions.airec";
  static const std::vector<json> rewrites = [] {
    std::vector<json> v;
    for (json &r : json::parse(readFile(stored / "recs.json")))
    {
      if (r["kind"] == "rewrite")
      {
        v.push_back(r);
      }
    }
    return v;
  }();
  Random r(seed);
  const json &rec = r.pick(rewrites);
  std::string file = rec["symbol"].get<std::string>() + ".ll";
  TempDir d;
  writeFile(d / "t.cpp", readFile(cases / "functions.cpp"));
  writeFile(d / "recs.json", json::array({rec}).dump());
  writeFile(d / file, damage(readFile(stored / file), r));
  return both(d / "t.cpp", d, {{"AIREC_RECS", (d / "recs.json").string()}, {"AIREC_REWRITE_DIR", d.d_path.string()}},
              "-O2");
}

static std::string join(const std::vector<std::string> &v)
{
  std::string s;
  for (auto &x : v)
  {
    s += (s.empty() ? "" : ",") + x;
  }
  return s;
}

static Comparison containers(uint64_t seed)
{
  Random r(seed);
  int n = r.pick(std::vector<int>{0, 1, 2, 5, 17, 40});
  std::string keyType = r.pick({"int", "std::string", "long"});
  std::string valueType = r.pick({"int", "double", "std::string", "std::vector<int>"});
  std::string kind = r.pick({"map", "unordered_map", "vector"});
  auto key = [&](int i) {
    if (keyType == "std::string")
    {
      return std::format("std::string(\"{}{}\")", std::string(r.pick(std::vector<int>{1, 9, 20}), 'k'), i);
    }
    return std::to_string(i * r.pick(std::vector<int>{1, 7, 1001}) - 50);
  };
  auto value = [&]() -> std::string {
    if (valueType == "int")
    {
      return std::to_string(r.between(-99, 99));
    }
    if (valueType == "double")
    {
      return std::format("{}", r.below(1 << 30) / double(1 << 30) + 0.5);
    }
    if (valueType == "std::string")
    {
      return '"' + std::string(r.below(30), 'v') + '"';
    }
    std::vector<std::string> v(r.below(4));
    for (auto &x : v)
    {
      x = std::to_string(r.below(9));
    }
    return "{" + join(v) + "}";
  };
  std::string show = valueType == "int"           ? R"(printf("%d ",x);)"
                     : valueType == "double"      ? R"(printf("%a ",x);)"
                     : valueType == "std::string" ? R"(printf("%zu%c ",x.size(),x.empty()?0:x[0]);)"
                                                  : R"(printf("%zu ",x.size()); for(int y:x)printf("%d ",y);)";
  std::string object, use;
  std::vector<std::string> items;
  if (kind == "vector")
  {
    for (int i = 0; i < n; i++)
    {
      items.push_back(value());
    }
    object = std::format("static const std::vector<{}> t={{{}}};", valueType, join(items));
    use = "for(size_t i=0;i<t.size();i++)show(t[i]);";
    if (n)
    {
      use += std::format("show(t[{}]);", r.below(n));
    }
  }
  else
  {
    std::vector<std::string> keys;
    for (int i = 0; i < n; i++)
    {
      keys.push_back(key(i));
      items.push_back(std::format("{{{},{}}}", keys.back(), value()));
    }
    object = std::format("static const std::{}<{},{}> t={{{}}};", kind, keyType, valueType, join(items));
    std::shuffle(keys.begin(), keys.end(), r.d_g);
    keys.resize(std::min<size_t>(keys.size(), 4));
    keys.push_back(key(99));
    for (auto &k : keys)
    {
      use += std::format("{{auto i=t.find({}); if(i==t.end())puts(\"none\"); else show(i->second);}}", k);
    }
    use += "for(auto&[k,v]:t)show(v); printf(\"%zu\",t.size());";
  }
  TempDir d;
  writeFile(d / "t.cpp", std::format("{}{}\n__attribute__((noinline)) void show(const {}&x){{{}}}\nint main(){{{}}}\n",
                                     includes, object, valueType, show, use));
  return both(d / "t.cpp", d, {{"AIREC_TRY_ALL", "1"}}, r.pick({"-O1", "-O2", "-O3"}));
}

int main(int argc, char **argv)
{
  binDir = selfDir(argv[0]);
  bool verbose = std::string_view(argv[argc - 1]) == "-v";
  argc -= verbose;
  size_t count = argc > 1 ? std::stoul(argv[1]) : 60;
  uint64_t first = argc > 2 ? std::stoull(argv[2]) : 0;
  auto done = parallel(count * 2, [&](size_t i) {
    return airec::safeExecute([&] { return i % 2 ? containers(first + i / 2) : answers(first + i / 2); },
                              [](const std::exception &e) { return Comparison{e.what(), ""}; });
  });
  std::map<std::string, int> totals;
  int bad = 0;
  for (size_t i = 0; i < done.size(); i++)
  {
    const char *kind = i % 2 ? "containers" : "answers";
    bool applied = done[i].applied();
    totals[std::format("{} {}", kind, applied ? "applied" : "rejected")]++;
    if (!done[i].d_error.empty())
    {
      bad++;
      printf("FAIL %s %zu: %s\n", kind, size_t(first + i / 2), done[i].d_error.c_str());
    }
    else if (verbose || (i % 2 && !applied))
    {
      printf("%s %zu: %s\n", kind, size_t(first + i / 2), done[i].d_log.substr(0, 230).c_str());
    }
  }
  for (auto &[name, n] : totals)
  {
    printf("%s: %d\n", name.c_str(), n);
  }
  printf("failures: %d\n", bad);
  return bad > 0;
}
