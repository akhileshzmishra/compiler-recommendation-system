// The open-source experiment. See experiment/README.md.
//
//   oss prepare  SOURCES WORK   pick the files, describe them, try the simple rules, write WORK/questions.json
//   oss evaluate WORK ANSWERS   check the model's answers and compare them with the simple rules
#include <regex>
#include <set>
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <two-phase-opt/tools/clang.h>
#include <two-phase-opt/tools/prompts.h>

static fs::path BinDir;

struct Library {
  std::string Name;
  Args Includes, Flags;
};

static const std::vector<Library> Libraries = {{"box2d", {"include", "src"}, {}},
                                               {"double-conversion", {"."}, {}},
                                               {"leveldb", {".", "include"}, {"-DLEVELDB_PLATFORM_POSIX=1"}},
                                               {"libjsoncpp", {"include"}, {}},
                                               {"pugixml", {"src"}, {}},
                                               {"re2", {"."}, {}},
                                               {"snappy", {"."}, {}},
                                               {"tinyxml2", {"."}, {}},
                                               {"woff2", {"include", "src"}, {}}};

struct Outcome {
  std::map<std::string, std::string> Applied, Rejected;
}; // symbol -> reason

static Outcome readReport(const std::string &Log)
{
  Outcome O;
  std::istringstream In(Log);
  static const std::regex Line("apply: (applied|rejected) ([^:]+): (.*)"), Stale("recommend: ([^:]+): (ignored.*)");
  std::smatch M;
  for (std::string L; std::getline(In, L);)
  {
    if (std::regex_match(L, M, Line))
    {
      (M[1] == "applied" ? O.Applied : O.Rejected)[M[2]] = M[3];
    }
    else if (std::regex_match(L, M, Stale))
    {
      O.Rejected[M[1]] = M[2];
    }
  }
  return O;
}

static Args compile(const json &File, const Args &More)
{
  return withPlugin(BinDir, File["flags"].get<Args>() + More + Args{File["path"].get<std::string>()});
}

static bool skipped(const std::string &Path)
{
  std::string P = Path;
  std::transform(P.begin(), P.end(), P.begin(), [](unsigned char C) { return tolower(C); });
  for (const char *W : {"test", "fuzz", "example", "bench", "/extern/"})
  {
    if (P.find(W) != std::string::npos)
    {
      return true;
    }
  }
  return false;
}

// Every file that compiles alone, ranked by functions defined in it: the first of each library, then the largest left.
static json pick(const fs::path &Sources, const fs::path &Work)
{
  std::vector<json> All;
  for (const Library &L : Libraries)
  {
    Args Flags{"-std=c++23", "-O2", "-w"};
    for (auto &I : L.Includes)
    {
      Flags.push_back("-I" + (Sources / L.Name / I).string());
    }
    if (fs::path Generated = Work / "generated" / L.Name; fs::exists(Generated))
    {
      Flags.push_back("-I" + Generated.string());
    }
    std::vector<std::string> Paths;
    for (auto &E : fs::recursive_directory_iterator(Sources / L.Name))
    {
      if (std::string X = E.path().extension();
          E.is_regular_file() && (X == ".cc" || X == ".cpp") && !skipped(fs::relative(E.path(), Sources)))
      {
        Paths.push_back(E.path());
      }
    }
    std::sort(Paths.begin(), Paths.end());
    for (auto &P : Paths)
    {
      All.push_back(
          {{"library", L.Name}, {"name", fs::relative(P, Sources).string()}, {"path", P}, {"flags", Flags + L.Flags}});
    }
  }
  auto Counts = parallel(All.size(), [&](size_t I) {
    TempDir T;
    if (run(compile(All[I], {"-fsyntax-only"}),
            {.Extra = {{"AIREC_REQUESTS", (T / "r").string()}}, .TimeoutSeconds = 60})
            .Code)
    {
      return -1;
    }
    int N = 0;
    for (auto &R : readJsonLines(T / "r"))
    {
      N += R["is"] == "function";
    }
    return N;
  });
  std::vector<size_t> Order;
  for (size_t I = 0; I < All.size(); I++)
  {
    if (Counts[I] >= 0)
    {
      Order.push_back(I);
    }
  }
  std::stable_sort(Order.begin(), Order.end(), [&](size_t A, size_t B) { return Counts[A] > Counts[B]; });
  json Picked = json::array();
  std::set<std::string> Seen;
  std::vector<size_t> Rest;
  for (size_t I : Order)
  {
    (Seen.insert(All[I]["library"]).second ? (void)Picked.push_back(All[I]) : Rest.push_back(I));
  }
  for (size_t I = 0; I < Rest.size() && Picked.size() < 10; I++)
  {
    Picked.push_back(All[Rest[I]]);
  }
  return Picked;
}

// What can be suggested without a model: a table for every function of one byte,
// and the most common constant argument seen at calls in the same file.
static json simpleRules(const std::vector<json> &Facts)
{
  static const std::map<std::string, std::pair<int, int>> Bytes = {
      {"uint8_t", {0, 255}}, {"unsigned char", {0, 255}}, {"uint8", {0, 255}},          {"_Bool", {0, 1}},
      {"bool", {0, 1}},      {"char", {-128, 127}},       {"signed char", {-128, 127}}, {"int8_t", {-128, 127}}};
  json Rules = json::array();
  for (const json &F : Facts)
  {
    if (F["is"] != "function")
    {
      continue;
    }
    std::string Type = F["type"];
    std::string Parameter = std::regex_replace(Type.substr(Type.find('(') + 1, Type.rfind(')') - Type.find('(') - 1),
                                               std::regex("\\bconst\\b| "), "");
    if (Parameter == "unsignedchar" || Parameter == "signedchar")
    {
      Parameter.insert(Parameter.find("char"), " ");
    }
    json Rule{{"symbol", F["symbol"]}, {"source_hash", F["source_hash"]}};
    if (auto B = Bytes.find(Parameter); B != Bytes.end())
    {
      Rule.update({{"kind", "table"}, {"lo", B->second.first}, {"hi", B->second.second}});
      Rules.push_back(Rule);
      continue;
    }
    int Most = 0;
    if (F.contains("constant_arguments"))
    {
      for (auto &[Index, Values] : F["constant_arguments"].items())
      {
        for (auto &[Value, Times] : Values.items())
        {
          if (Times.get<int>() > Most)
          {
            Most = Times;
            Rule.update({{"kind", "specialize"}, {"param", std::stoi(Index)}, {"value", std::stoll(Value)}});
          }
        }
      }
    }
    if (Most)
    {
      Rules.push_back(Rule);
    }
  }
  return Rules;
}

// The IR of the functions that a rewrite could be proven for: whole numbers in and out, no memory, no calls.
static json rewritable(const json &File, const std::vector<json> &Facts)
{
  TempDir T;
  json Recs = json::array();
  for (const json &F : Facts)
  {
    if (F["is"] == "function")
    {
      Recs.push_back({{"symbol", F["symbol"]}, {"source_hash", F["source_hash"]}, {"kind", "rewrite"}});
    }
  }
  writeFile(T / "recs.json", Recs.dump());
  fs::create_directory(T / "ir");
  Result R =
      run(compile(File, {"-c", "-o", "/dev/null"}),
          {.Extra = {{"AIREC_RECS", (T / "recs.json").string()}, {"AIREC_REWRITE_REQUESTS", (T / "ir").string()}}});
  airec::throwRunTimeErrorIf(R.Code != 0, R.Err);
  static const std::regex Memory("\\b(load|store|alloca|invoke|ptr|float|double)\\b"), Call("call (?!.*@llvm\\.)");
  json Out = json::object();
  std::map<std::string, std::string> Sorted;
  for (auto &E : fs::directory_iterator(T / "ir"))
  {
    std::string Text = readFile(E.path()), Symbol = E.path().filename();
    Symbol.resize(Symbol.size() - strlen(".req.ll"));
    Text.erase(0, Text.find('\n') + 1); // the idea line, empty here
    size_t At = Text.find("define ");
    std::string Body = Text.substr(At), Head = Body.substr(0, Body.find('\n'));
    if (std::regex_search(Head, Memory) || Head.find(" void @") != std::string::npos ||
        Head.find("()") != std::string::npos)
    {
      continue;
    }
    bool Bad = false;
    std::istringstream In(Body);
    for (std::string L; !Bad && std::getline(In, L);)
    {
      Bad = std::regex_search(L, Memory) || std::regex_search(L, Call);
    }
    if (!Bad)
    {
      Sorted[Symbol] = Text;
    }
  }
  for (auto &[S, X] : Sorted)
  {
    Out[S] = X;
  }
  return Out;
}

static fs::path folder(const fs::path &Work, size_t I) { return Work / std::format("file{:02}", I); }

static int prepare(const fs::path &Sources, const fs::path &Work)
{
  fs::create_directories(Work);
  json Files = pick(Sources, Work);
  writeFile(Work / "files.json", Files.dump(1) + "\n");

  struct Prepared {
    json Question;
    Outcome Rules;
    size_t Tried = 0;
  };

  auto Done = parallel(Files.size(), [&](size_t I) {
    const json &F = Files[I];
    fs::path D = folder(Work, I);
    fs::create_directories(D);
    Result Described =
        run(compile(F, {"-fsyntax-only"}), {.Extra = {{"AIREC_REQUESTS", (D / "facts.jsonl").string()}}});
    airec::throwRunTimeErrorIf(Described.Code != 0, Described.Err);
    auto Facts = readJsonLines(D / "facts.jsonl");
    Prepared P;
    P.Question = {{"name", F["name"]}, {"facts", readFile(D / "facts.jsonl")}, {"ir", rewritable(F, Facts)}};
    json Rules = simpleRules(Facts);
    P.Tried = Rules.size();
    writeFile(D / "rules.json", Rules.dump(1) + "\n");
    Result R =
        run(compile(F, {"-c", "-o", (D / "rules.o").string()}),
            {.Extra = {{"AIREC_REPORT", "1"}, {"AIREC_TRY_ALL", "1"}, {"AIREC_RECS", (D / "rules.json").string()}}});
    airec::throwRunTimeErrorIf(R.Code != 0, R.Err);
    writeFile(D / "rules.log", R.Err);
    P.Rules = readReport(R.Err);
    return P;
  });
  json Questions{{"files", json::array()}};
  size_t Total = 0;
  for (size_t I = 0; I < Files.size(); I++)
  {
    const Prepared &P = Done[I];
    Questions["files"].push_back(P.Question);
    Total += P.Rules.Applied.size();
    printf("%-48s %4zu KB of facts, %2zu rewritable, %2zu rules tried, %2zu accepted\n",
           Files[I]["name"].get<std::string>().c_str(),
           P.Question["facts"].get_ref<const std::string &>().size() / 1024, P.Question["ir"].size(), P.Tried,
           P.Rules.Applied.size());
    for (auto &[S, Why] : P.Rules.Applied)
    {
      printf("    %s: %s\n", S.c_str(), Why.c_str());
    }
  }
  writeFile(Work / "questions.json", Questions.dump() + "\n");
  printf("%zu changes accepted without a model\n", Total);
  return 0;
}

static int evaluate(const fs::path &Work, const fs::path &AnswerFile)
{
  const json Files = json::parse(readFile(Work / "files.json")), Answers = json::parse(readFile(AnswerFile));

  struct Checked {
    Outcome Model;
    std::string Problem;
    size_t Recommended = 0;
  };

  auto Done = parallel(Files.size(), [&](size_t I) {
    Checked C;
    std::string Name = Files[I]["name"];
    if (!Answers.contains("recommend/" + Name))
    {
      return C.Problem = "no answer", C;
    }
    json Recs = json::parse(stripFence(Answers["recommend/" + Name]["text"]), nullptr, false);
    if (!Recs.is_array())
    {
      return C.Problem = "the answer is not a JSON array", C;
    }
    C.Recommended = Recs.size();
    fs::path D = folder(Work, I) / "model";
    fs::create_directories(D);
    writeFile(D / "recs.json", Recs.dump(1) + "\n");
    std::string Prefix = "rewrite/" + Name + "/";
    for (auto &[K, A] : Answers.items())
    {
      if (K.starts_with(Prefix) && K.find('/', Prefix.size()) == std::string::npos)
      {
        writeFile(D / (K.substr(Prefix.size()) + ".ll"), stripFence(A["text"]));
      }
    }
    Result R = run(compile(Files[I], {"-c", "-o", (D / "model.o").string()}),
                   {.Extra = {{"AIREC_REPORT", "1"},
                              {"AIREC_RECS", (D / "recs.json").string()},
                              {"AIREC_REWRITE_DIR", D.string()}}});
    writeFile(D / "model.log", R.Err);
    if (R.Code)
    {
      C.Problem = "THE COMPILER FAILED, see " + (D / "model.log").string();
    }
    C.Model = readReport(R.Err);
    return C;
  });
  size_t Beyond = 0;
  for (size_t I = 0; I < Files.size(); I++)
  {
    Outcome Rules = readReport(readFile(folder(Work, I) / "rules.log"));
    const Checked &C = Done[I];
    printf("%s: %zu recommended, %zu accepted, %zu rejected%s%s\n", Files[I]["name"].get<std::string>().c_str(),
           C.Recommended, C.Model.Applied.size(), C.Model.Rejected.size(), C.Problem.empty() ? "" : ", ",
           C.Problem.c_str());
    for (auto &[S, Why] : C.Model.Applied)
    {
      bool New = !Rules.Applied.contains(S);
      Beyond += New;
      printf("    %s %s: %s\n", New ? "NEW " : "same", S.c_str(), Why.c_str());
    }
    for (auto &[S, Why] : C.Model.Rejected)
    {
      printf("    no   %s: %s\n", S.c_str(), Why.c_str());
    }
  }
  printf("%zu accepted changes that the simple rules did not find\n", Beyond);
  return 0;
}

static int runExperiment(int Argc, char **Argv)
{
  BinDir = selfDir(Argv[0]);
  std::string Step = Argc == 4 ? Argv[1] : "";
  if (Step == "prepare")
  {
    return prepare(fs::absolute(Argv[2]), fs::absolute(Argv[3]));
  }
  if (Step == "evaluate")
  {
    return evaluate(fs::absolute(Argv[2]), Argv[3]);
  }
  fprintf(stderr, "oss prepare SOURCES WORK\noss evaluate WORK ANSWERS\n");
  return 1;
}

int main(int Argc, char **Argv)
{
  return airec::safeMain("oss", [&] { return runExperiment(Argc, Argv); });
}
