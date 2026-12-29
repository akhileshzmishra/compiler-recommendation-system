// Two random tests. fuzz_tests [count] [seed]
//   answers:    damages correct rewrite answers at random. Whatever the checker
//               accepts must still print the same results.
//   containers: random contents, types and lookups, frozen and compared.
#include <random>
#include <regex>
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tests/compare.h>

struct Random {
  std::mt19937_64 G;

  explicit Random(uint64_t Seed) : G(Seed) {}

  int below(int N) { return int(G() % uint64_t(N)); }

  int between(int Lo, int Hi) { return Lo + below(Hi - Lo); } // Hi is not included

  template <class T> const T &pick(const std::vector<T> &V) { return V[below(int(V.size()))]; }

  std::string pick(std::initializer_list<const char *> V) { return V.begin()[below(int(V.size()))]; }
};

// Replaces group 1 of one random match.
template <class F> static void replaceOne(std::string &Text, const char *Pattern, F With, Random &R)
{
  std::regex Re(Pattern);
  std::vector<std::smatch> All(std::sregex_iterator(Text.begin(), Text.end(), Re), {});
  if (All.empty())
  {
    return;
  }
  const std::smatch &M = R.pick(All);
  size_t At = M.position(1), Length = M.length(1);
  std::string New = With(M[1].str());
  Text.replace(At, Length, New);
}

static std::string damage(std::string T, Random &R)
{
  for (int N = R.below(3) == 0 ? 2 : 1; N--;)
  {
    switch (R.below(5))
    {
    case 0:
      replaceOne(
          T, "= (add|sub|xor|or|and|lshr|shl|ashr)(?= i32)",
          [&](const std::string &) {
            return R.pick({"add", "sub", "xor", "or", "and", "lshr", "shl", "ashr", "mul", "add nsw", "sub nuw",
                           "shl nuw", "lshr exact", "or disjoint"});
          },
          R);
      break;
    case 1:
      replaceOne(
          T, ", (\\d+)(?=\n)",
          [&](const std::string &Old) {
            return std::to_string(std::stoll(Old) + R.pick(std::vector<int>{-1, 1, 2, 16}));
          },
          R);
      break;
    case 2: replaceOne(T, "i1 (true|false)", [&](const std::string &) { return R.pick({"true", "false"}); }, R); break;
    case 3:
      replaceOne(
          T, "icmp (\\w+)",
          [&](const std::string &) { return R.pick({"ult", "ule", "ugt", "uge", "slt", "sgt", "eq", "ne"}); }, R);
      break;
    case 4: {
      std::regex Re("(%\\w+) =");
      std::vector<std::string> Names;
      for (std::sregex_iterator I(T.begin(), T.end(), Re), E; I != E; ++I)
      {
        Names.push_back((*I)[1]);
      }
      if (!Names.empty())
      {
        replaceOne(T, "ret i32 (%\\w+)", [&](const std::string &) { return R.pick(Names); }, R);
      }
    }
    }
  }
  return T;
}

static Comparison answers(uint64_t Seed)
{
  static const fs::path Stored = Cases / "functions.airec";
  static const std::vector<json> Rewrites = [] {
    std::vector<json> V;
    for (json &R : json::parse(readFile(Stored / "recs.json")))
    {
      if (R["kind"] == "rewrite")
      {
        V.push_back(R);
      }
    }
    return V;
  }();
  Random R(Seed);
  const json &Rec = R.pick(Rewrites);
  std::string File = Rec["symbol"].get<std::string>() + ".ll";
  TempDir D;
  writeFile(D / "t.cpp", readFile(Cases / "functions.cpp"));
  writeFile(D / "recs.json", json::array({Rec}).dump());
  writeFile(D / File, damage(readFile(Stored / File), R));
  return both(D / "t.cpp", D, {{"AIREC_RECS", (D / "recs.json").string()}, {"AIREC_REWRITE_DIR", D.Path.string()}},
              "-O2");
}

static std::string join(const std::vector<std::string> &V)
{
  std::string S;
  for (auto &X : V)
  {
    S += (S.empty() ? "" : ",") + X;
  }
  return S;
}

static Comparison containers(uint64_t Seed)
{
  Random R(Seed);
  int N = R.pick(std::vector<int>{0, 1, 2, 5, 17, 40});
  std::string KeyType = R.pick({"int", "std::string", "long"});
  std::string ValueType = R.pick({"int", "double", "std::string", "std::vector<int>"});
  std::string Kind = R.pick({"map", "unordered_map", "vector"});
  auto Key = [&](int I) {
    if (KeyType == "std::string")
    {
      return std::format("std::string(\"{}{}\")", std::string(R.pick(std::vector<int>{1, 9, 20}), 'k'), I);
    }
    return std::to_string(I * R.pick(std::vector<int>{1, 7, 1001}) - 50);
  };
  auto Value = [&]() -> std::string {
    if (ValueType == "int")
    {
      return std::to_string(R.between(-99, 99));
    }
    if (ValueType == "double")
    {
      return std::format("{}", R.below(1 << 30) / double(1 << 30) + 0.5);
    }
    if (ValueType == "std::string")
    {
      return '"' + std::string(R.below(30), 'v') + '"';
    }
    std::vector<std::string> V(R.below(4));
    for (auto &X : V)
    {
      X = std::to_string(R.below(9));
    }
    return "{" + join(V) + "}";
  };
  std::string Show = ValueType == "int"           ? R"(printf("%d ",x);)"
                     : ValueType == "double"      ? R"(printf("%a ",x);)"
                     : ValueType == "std::string" ? R"(printf("%zu%c ",x.size(),x.empty()?0:x[0]);)"
                                                  : R"(printf("%zu ",x.size()); for(int y:x)printf("%d ",y);)";
  std::string Object, Use;
  std::vector<std::string> Items;
  if (Kind == "vector")
  {
    for (int I = 0; I < N; I++)
    {
      Items.push_back(Value());
    }
    Object = std::format("static const std::vector<{}> t={{{}}};", ValueType, join(Items));
    Use = "for(size_t i=0;i<t.size();i++)show(t[i]);";
    if (N)
    {
      Use += std::format("show(t[{}]);", R.below(N));
    }
  }
  else
  {
    std::vector<std::string> Keys;
    for (int I = 0; I < N; I++)
    {
      Keys.push_back(Key(I));
      Items.push_back(std::format("{{{},{}}}", Keys.back(), Value()));
    }
    Object = std::format("static const std::{}<{},{}> t={{{}}};", Kind, KeyType, ValueType, join(Items));
    std::shuffle(Keys.begin(), Keys.end(), R.G);
    Keys.resize(std::min<size_t>(Keys.size(), 4));
    Keys.push_back(Key(99));
    for (auto &K : Keys)
    {
      Use += std::format("{{auto i=t.find({}); if(i==t.end())puts(\"none\"); else show(i->second);}}", K);
    }
    Use += "for(auto&[k,v]:t)show(v); printf(\"%zu\",t.size());";
  }
  TempDir D;
  writeFile(D / "t.cpp", std::format("{}{}\n__attribute__((noinline)) void show(const {}&x){{{}}}\nint main(){{{}}}\n",
                                     Includes, Object, ValueType, Show, Use));
  return both(D / "t.cpp", D, {{"AIREC_TRY_ALL", "1"}}, R.pick({"-O1", "-O2", "-O3"}));
}

int main(int Argc, char **Argv)
{
  BinDir = selfDir(Argv[0]);
  bool Verbose = std::string_view(Argv[Argc - 1]) == "-v";
  Argc -= Verbose;
  size_t Count = Argc > 1 ? std::stoul(Argv[1]) : 60;
  uint64_t First = Argc > 2 ? std::stoull(Argv[2]) : 0;
  auto Done = parallel(Count * 2, [&](size_t I) {
    return airec::safeExecute([&] { return I % 2 ? containers(First + I / 2) : answers(First + I / 2); },
                              [](const std::exception &E) { return Comparison{E.what(), ""}; });
  });
  std::map<std::string, int> Totals;
  int Bad = 0;
  for (size_t I = 0; I < Done.size(); I++)
  {
    const char *Kind = I % 2 ? "containers" : "answers";
    bool Applied = Done[I].applied();
    Totals[std::format("{} {}", Kind, Applied ? "applied" : "rejected")]++;
    if (!Done[I].Error.empty())
    {
      Bad++;
      printf("FAIL %s %zu: %s\n", Kind, size_t(First + I / 2), Done[I].Error.c_str());
    }
    else if (Verbose || (I % 2 && !Applied))
    {
      printf("%s %zu: %s\n", Kind, size_t(First + I / 2), Done[I].Log.substr(0, 230).c_str());
    }
  }
  for (auto &[Name, N] : Totals)
  {
    printf("%s: %d\n", Name.c_str(), N);
  }
  printf("failures: %d\n", Bad);
  return Bad > 0;
}
