// Runs the two model phases for one C++ file, then builds it.
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <two-phase-opt/tools/clang.h>
#include <two-phase-opt/tools/prompts.h>

static constexpr const char *Usage =
    R"(airec suggest file.cpp [clang flags]   recommend: source facts -> recommendations
airec rewrite file.cpp [clang flags]   rewrite:   idea + IR    -> replacement IR
airec build   file.cpp [clang flags]   normal build, no model involved

Answers are stored in file.airec/ and are meant to be committed. `suggest` and
`rewrite` need AIREC_MODEL, a command that reads a prompt on stdin and prints
the answer. That command decides where the code is sent; nothing is sent
anywhere by default.
)";

static std::string ask(std::string Prompt)
{
  std::string Command = getenvOr("AIREC_MODEL", "");
  airec::throwRunTimeErrorIf(Command.empty(),
                             "Set AIREC_MODEL to a command that reads a prompt on stdin and prints the answer.");
  Result R = run({"/bin/sh", "-c", Command}, {.Input = std::move(Prompt)});
  airec::throwRunTimeErrorIf(
      R.Code != 0, [&] { return std::format("the model command failed with exit code {}\n{}", R.Code, R.Err); });
  return stripFence(R.Out);
}

static int tool(int Argc, char **Argv)
{
  std::string Step = Argc > 1 ? Argv[1] : "";
  if (Argc < 3 || (Step != "suggest" && Step != "rewrite" && Step != "build"))
  {
    fputs(Usage, stderr);
    return 1;
  }
  std::string Source = Argv[2];
  Args Flags(Argv + 3, Argv + Argc);
  if (Flags.empty())
  {
    Flags = {"-std=c++23", "-O2"};
  }
  fs::path Bin = selfDir(Argv[0]), Dir = fs::path(Source).replace_extension(".airec");
  fs::create_directories(Dir);
  Env Stored{{"AIREC_RECS", (Dir / "recs.json").string()}, {"AIREC_REWRITE_DIR", Dir.string()}};
  auto Clang = [&](const Args &More, const Env &E) {
    return run(withPlugin(Bin, Flags + More + Args{Source}), {.Extra = E, .Capture = false}).Code;
  };
  if (Step == "build")
  {
    return Clang({}, Stored);
  }

  TempDir T;
  if (Step == "suggest")
  {
    fs::path Requests = T / "requests.jsonl";
    if (Clang({"-fsyntax-only"}, {{"AIREC_REQUESTS", Requests.string()}}))
    {
      return 1;
    }
    json Recs = json::parse(ask(std::string(RecommendPrompt) + readFile(Requests)));
    airec::throwRunTimeErrorIf(!Recs.is_array(), "the model did not answer with a JSON array");
    writeFile(Dir / "recs.json", Recs.dump(1) + "\n");
    printf("%zu recommendations written to %s/recs.json\n", Recs.size(), Dir.c_str());
    return 0;
  }
  Env E = Stored;
  E["AIREC_REWRITE_REQUESTS"] = T.Path.string();
  if (Clang({"-c", "-o", "/dev/null"}, E))
  {
    return 1;
  }
  constexpr std::string_view Suffix = ".req.ll";
  std::vector<fs::path> Requests;
  for (auto &F : fs::directory_iterator(T.Path))
  {
    if (F.path().filename().string().ends_with(Suffix))
    {
      Requests.push_back(F.path());
    }
  }
  std::sort(Requests.begin(), Requests.end());
  for (auto &Q : Requests)
  {
    std::string Name = Q.filename().string();
    Name.resize(Name.size() - Suffix.size());
    writeFile(Dir / (Name + ".ll"), ask(std::string(RewritePrompt) + readFile(Q)));
    printf("answer stored for %s\n", Name.c_str());
  }
  return 0;
}

int main(int Argc, char **Argv)
{
  return airec::safeMain("airec", [&] { return tool(Argc, Argv); });
}
