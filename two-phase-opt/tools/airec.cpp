// Runs the two model phases for one C++ file, then builds it.
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <two-phase-opt/tools/clang.h>
#include <two-phase-opt/tools/prompts.h>

static constexpr const char *usage =
    R"(airec suggest file.cpp [clang flags]   recommend: source facts -> recommendations
airec rewrite file.cpp [clang flags]   rewrite:   idea + IR    -> replacement IR
airec build   file.cpp [clang flags]   normal build, no model involved

Answers are stored in file.airec/ and are meant to be committed. `suggest` and
`rewrite` need AIREC_MODEL, a command that reads a prompt on stdin and prints
the answer. That command decides where the code is sent; nothing is sent
anywhere by default.
)";

static std::string ask(std::string prompt)
{
  std::string command = getenvOr("AIREC_MODEL", "");
  airec::throwRunTimeErrorIf(command.empty(),
                             "Set AIREC_MODEL to a command that reads a prompt on stdin and prints the answer.");
  Result r = run({"/bin/sh", "-c", command}, {.d_input = std::move(prompt)});
  airec::throwRunTimeErrorIf(
      r.d_code != 0, [&] { return std::format("the model command failed with exit code {}\n{}", r.d_code, r.d_err); });
  return stripFence(r.d_out);
}

static int tool(int argc, char **argv)
{
  std::string step = argc > 1 ? argv[1] : "";
  if (argc < 3 || (step != "suggest" && step != "rewrite" && step != "build"))
  {
    fputs(usage, stderr);
    return 1;
  }
  std::string source = argv[2];
  Args flags(argv + 3, argv + argc);
  if (flags.empty())
  {
    flags = {"-std=c++23", "-O2"};
  }
  fs::path bin = selfDir(argv[0]), dir = fs::path(source).replace_extension(".airec");
  fs::create_directories(dir);
  Env stored{{"AIREC_RECS", (dir / "recs.json").string()}, {"AIREC_REWRITE_DIR", dir.string()}};
  auto clang = [&](const Args &more, const Env &e) {
    return run(withPlugin(bin, flags + more + Args{source}), {.d_extra = e, .d_capture = false}).d_code;
  };
  if (step == "build")
  {
    return clang({}, stored);
  }

  TempDir t;
  if (step == "suggest")
  {
    fs::path requests = t / "requests.jsonl";
    if (clang({"-fsyntax-only"}, {{"AIREC_REQUESTS", requests.string()}}))
    {
      return 1;
    }
    json recs = json::parse(ask(std::string(recommendPrompt) + readFile(requests)));
    airec::throwRunTimeErrorIf(!recs.is_array(), "the model did not answer with a JSON array");
    writeFile(dir / "recs.json", recs.dump(1) + "\n");
    printf("%zu recommendations written to %s/recs.json\n", recs.size(), dir.c_str());
    return 0;
  }
  Env e = stored;
  e["AIREC_REWRITE_REQUESTS"] = t.d_path.string();
  if (clang({"-c", "-o", "/dev/null"}, e))
  {
    return 1;
  }
  constexpr std::string_view suffix = ".req.ll";
  std::vector<fs::path> requests;
  for (auto &f : fs::directory_iterator(t.d_path))
  {
    if (f.path().filename().string().ends_with(suffix))
    {
      requests.push_back(f.path());
    }
  }
  std::sort(requests.begin(), requests.end());
  for (auto &q : requests)
  {
    std::string name = q.filename().string();
    name.resize(name.size() - suffix.size());
    writeFile(dir / (name + ".ll"), ask(std::string(rewritePrompt) + readFile(q)));
    printf("answer stored for %s\n", name.c_str());
  }
  return 0;
}

int main(int argc, char **argv)
{
  return airec::safeMain("airec", [&] { return tool(argc, argv); });
}
