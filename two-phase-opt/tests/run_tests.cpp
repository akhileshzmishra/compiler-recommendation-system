// Compiles every case with and without the plugin and compares what it prints.
//   safe:           the listed number of changes must be applied, and the output must not change
//   freeze, advice: nothing may be applied, and the output must not change
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tests/compare.h>

struct Job {
  std::string Kind;
  size_t Index;
  std::string Name, Level;
};

struct Verdict {
  std::string Error, Reason;
};

// The last thing the plugin said, without its prefix.
static std::string lastReason(const std::string &Log)
{
  std::string Last;
  std::istringstream In(Log);
  for (std::string L; std::getline(In, L);)
  {
    if (L.starts_with("recommend: ") || L.starts_with("apply: "))
    {
      Last = L.substr(L.find(": ") + 2);
      if (Last.starts_with("rejected "))
      {
        Last = Last.substr(9);
      }
    }
  }
  return Last;
}

static Verdict check(const Job &J)
{
  TempDir D;
  fs::path Source = D / "t.cpp";
  Env E;
  int Expected = 0;
  if (J.Kind == "safe")
  {
    Expected = SafeCases[J.Index].Applied;
    Source = Cases / (J.Name + ".cpp");
    fs::path A = Cases / (J.Name + ".airec");
    if (fs::exists(A))
    {
      E = {{"AIREC_RECS", (A / "recs.json").string()}, {"AIREC_REWRITE_DIR", A.string()}};
    }
    else
    {
      E = {{"AIREC_TRY_ALL", "1"}};
    }
  }
  else if (J.Kind == "freeze")
  {
    writeFile(Source, std::string(Includes) + FreezeCases[J.Index].Program);
    E = {{"AIREC_TRY_ALL", "1"}};
  }
  else
  {
    const AdviceCase &C = AdviceCases[J.Index];
    writeFile(Source, std::format("{}{}\nint main(){{{}}}\n", Includes, C.Function, C.Main));
    quiet(withPlugin(BinDir, {"-std=c++23", "-fsyntax-only", Source.string()}),
          {{"AIREC_REQUESTS", (D / "requests").string()}});
    json Rec;
    for (json &R : readJsonLines(D / "requests"))
    {
      if (R["name"] == "f")
      {
        Rec = {{"symbol", R["symbol"]}, {"source_hash", R["source_hash"]}};
        break;
      }
    }
    if (Rec.is_null())
    {
      return {"the recommend phase did not describe the function", ""};
    }
    Rec.update(json::parse(C.Advice));
    writeFile(D / "recs.json", json::array({Rec}).dump());
    if (C.IR)
    {
      writeFile(D / (Rec["symbol"].get<std::string>() + ".ll"), C.IR);
    }
    E = {{"AIREC_RECS", (D / "recs.json").string()}, {"AIREC_REWRITE_DIR", D.Path.string()}};
  }
  Comparison R = both(Source, D, E, J.Level);
  if (R.Error.empty() && R.applied() != Expected)
  {
    R.Error = J.Kind == "safe" ? std::format("applied {}, expected {}\n{}", R.applied(), Expected, R.Log)
                               : "ACCEPTED: " + R.Log;
  }
  return {R.Error, lastReason(R.Log)};
}

int main(int Argc, char **Argv)
{
  BinDir = selfDir(Argv[0]);
  bool Verbose = Argc > 1 && std::string_view(Argv[1]) == "-v";
  std::vector<Job> Jobs;
  for (const char *Level : {"-O1", "-O2", "-O3"})
  {
    auto Add = [&](const char *Kind, auto &Table) {
      for (size_t I = 0; I < std::size(Table); I++)
      {
        Jobs.push_back({Kind, I, Table[I].Name, Level});
      }
    };
    Add("safe", SafeCases);
    Add("freeze", FreezeCases);
    Add("advice", AdviceCases);
  }
  auto Verdicts = parallel(Jobs.size(), [&](size_t I) {
    return airec::safeExecute([&] { return check(Jobs[I]); },
                              [](const std::exception &E) { return Verdict{E.what(), ""}; });
  });
  size_t Bad = 0;
  for (size_t I = 0; I < Jobs.size(); I++)
  {
    const Job &J = Jobs[I];
    const Verdict &V = Verdicts[I];
    if (!V.Error.empty())
    {
      Bad++;
      printf("FAIL %s/%s %s: %s\n", J.Kind.c_str(), J.Name.c_str(), J.Level.c_str(), V.Error.c_str());
    }
    else if (Verbose && J.Level == "-O2" && J.Kind != "safe")
    {
      printf("ok   %s/%s: %s\n", J.Kind.c_str(), J.Name.c_str(), V.Reason.empty() ? "left alone" : V.Reason.c_str());
    }
  }
  printf("%zu of %zu passed\n", Jobs.size() - Bad, Jobs.size());
  return Bad > 0;
}
