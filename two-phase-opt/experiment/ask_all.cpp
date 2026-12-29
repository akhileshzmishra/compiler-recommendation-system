// Asks Claude about every file in questions.json and writes answers.json. Needs a
// C++23 compiler, curl and a Claude API sign-in, but not Clang 20 or the plugin.
//
//   ask_all questions.json answers.json
//
// Finished answers are saved as they arrive. Run it again to continue after an error.
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tools/claude.h>
#include <two-phase-opt/tools/prompts.h>

static int askAllQuestions(int Argc, char **Argv)
{
  if (Argc != 3)
  {
    fprintf(stderr, "ask_all questions.json answers.json\n");
    return 1;
  }
  const json Questions = json::parse(readFile(Argv[1]));
  const fs::path Saved = Argv[2];
  json Answers = fs::exists(Saved) ? json::parse(readFile(Saved)) : json::object();
  ClaudeOptions O;
  O.Model = getenvOr("AIREC_CLAUDE_MODEL", O.Model);
  O.Effort = getenvOr("AIREC_CLAUDE_EFFORT", O.Effort);
  O.Url = getenvOr("AIREC_CLAUDE_URL", O.Url);
  std::mutex M;
  int Failures = 0;

  auto Ask = [&](const std::string &Key, const std::string &Label, const std::string &Prompt) {
    {
      std::lock_guard Lock(M);
      if (Answers.contains(Key))
      {
        return;
      }
      printf("asking about %s\n", Label.c_str());
      fflush(stdout);
    }
    airec::safeExecute(
        [&] {
          ClaudeAnswer A = askClaude(Prompt, O);
          std::lock_guard Lock(M);
          Answers[Key] = {{"text", A.Text}, {"model", A.Model}, {"effort", O.Effort}, {"usage", A.Usage}};
          fs::path New = Saved.string() + ".new"; // written aside first, so a stop cannot damage the file
          writeFile(New, Answers.dump(1) + "\n");
          fs::rename(New, Saved);
        },
        [&](const std::exception &E) {
          std::lock_guard Lock(M);
          Failures++;
          fprintf(stderr, "%s: %s\n", Label.c_str(), E.what());
        });
  };

  const json &Files = Questions.at("files");
  parallel(
      Files.size(),
      [&](size_t I) {
        Ask("recommend/" + Files[I]["name"].get<std::string>(), Files[I]["name"],
            std::string(RecommendPrompt) + Files[I]["facts"].get<std::string>());
        return 0;
      },
      3);

  struct Rewrite {
    std::string Key, Label, Prompt;
  };

  std::vector<Rewrite> Rewrites;
  for (const json &F : Files)
  {
    std::string Name = F["name"];
    if (!Answers.contains("recommend/" + Name))
    {
      continue;
    }
    json Recs = json::parse(stripFence(Answers["recommend/" + Name]["text"]), nullptr, false);
    if (!Recs.is_array())
    {
      continue; // counted as a bad answer when the results are read
    }
    for (const json &R : Recs)
    {
      if (!R.is_object() || !R.contains("symbol") || !R["symbol"].is_string() || R.value("kind", "") != "rewrite")
      {
        continue;
      }
      std::string Symbol = R["symbol"];
      if (!F["ir"].contains(Symbol))
      {
        continue; // the apply phase cannot check this function, so an answer would be wasted
      }
      std::string Idea = R.contains("idea") && R["idea"].is_string() ? R["idea"].get<std::string>() : "";
      std::replace(Idea.begin(), Idea.end(), '\n', ' ');
      Rewrites.push_back({"rewrite/" + Name + "/" + Symbol, Symbol,
                          std::string(RewritePrompt) + "; idea: " + Idea + "\n" + F["ir"][Symbol].get<std::string>()});
    }
  }
  parallel(
      Rewrites.size(),
      [&](size_t I) {
        Ask(Rewrites[I].Key, Rewrites[I].Label, Rewrites[I].Prompt);
        return 0;
      },
      3);

  long long In = 0, Out = 0;
  for (auto &[K, A] : Answers.items())
  {
    In += A["usage"].value("input_tokens", 0);
    Out += A["usage"].value("output_tokens", 0);
  }
  printf("%zu answers in %s, %lld input and %lld output tokens, %d failed\n", Answers.size(), Saved.c_str(), In, Out,
         Failures);
  return Failures > 0;
}

int main(int Argc, char **Argv)
{
  return airec::safeMain("ask_all", [&] { return askAllQuestions(Argc, Argv); });
}
