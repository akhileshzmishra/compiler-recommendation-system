// Asks Claude about every file in questions.json and writes answers.json. Needs a
// C++23 compiler, curl and a Claude API sign-in, but not Clang 20 or the plugin.
//
//   ask_all questions.json answers.json
//
// Finished answers are saved as they arrive. Run it again to continue after an error.
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tools/claude.h>
#include <two-phase-opt/tools/prompts.h>

static int askAllQuestions(int argc, char **argv)
{
  if (argc != 3)
  {
    fprintf(stderr, "ask_all questions.json answers.json\n");
    return 1;
  }
  const json questions = json::parse(readFile(argv[1]));
  const fs::path saved = argv[2];
  json answers = fs::exists(saved) ? json::parse(readFile(saved)) : json::object();
  ClaudeOptions o;
  o.d_model = getenvOr("AIREC_CLAUDE_MODEL", o.d_model);
  o.d_effort = getenvOr("AIREC_CLAUDE_EFFORT", o.d_effort);
  o.d_url = getenvOr("AIREC_CLAUDE_URL", o.d_url);
  std::mutex m;
  int failures = 0;

  auto ask = [&](const std::string &key, const std::string &label, const std::string &prompt) {
    {
      std::lock_guard lock(m);
      if (answers.contains(key))
      {
        return;
      }
      printf("asking about %s\n", label.c_str());
      fflush(stdout);
    }
    airec::safeExecute(
        [&] {
          ClaudeAnswer a = askClaude(prompt, o);
          std::lock_guard lock(m);
          answers[key] = {{"text", a.d_text}, {"model", a.d_model}, {"effort", o.d_effort}, {"usage", a.d_usage}};
          fs::path newFile = saved.string() + ".new"; // written aside first, so a stop cannot damage the file
          writeFile(newFile, answers.dump(1) + "\n");
          fs::rename(newFile, saved);
        },
        [&](const std::exception &e) {
          std::lock_guard lock(m);
          failures++;
          fprintf(stderr, "%s: %s\n", label.c_str(), e.what());
        });
  };

  const json &files = questions.at("files");
  parallel(
      files.size(),
      [&](size_t i) {
        ask("recommend/" + files[i]["name"].get<std::string>(), files[i]["name"],
            std::string(recommendPrompt) + files[i]["facts"].get<std::string>());
        return 0;
      },
      3);

  struct Rewrite {
    std::string d_key, d_label, d_prompt;
  };

  std::vector<Rewrite> rewrites;
  for (const json &f : files)
  {
    std::string name = f["name"];
    if (!answers.contains("recommend/" + name))
    {
      continue;
    }
    json recs = json::parse(stripFence(answers["recommend/" + name]["text"]), nullptr, false);
    if (!recs.is_array())
    {
      continue; // counted as a bad answer when the results are read
    }
    for (const json &r : recs)
    {
      if (!r.is_object() || !r.contains("symbol") || !r["symbol"].is_string() || r.value("kind", "") != "rewrite")
      {
        continue;
      }
      std::string symbol = r["symbol"];
      if (!f["ir"].contains(symbol))
      {
        continue; // the apply phase cannot check this function, so an answer would be wasted
      }
      std::string idea = r.contains("idea") && r["idea"].is_string() ? r["idea"].get<std::string>() : "";
      std::replace(idea.begin(), idea.end(), '\n', ' ');
      rewrites.push_back({"rewrite/" + name + "/" + symbol, symbol,
                          std::string(rewritePrompt) + "; idea: " + idea + "\n" + f["ir"][symbol].get<std::string>()});
    }
  }
  parallel(
      rewrites.size(),
      [&](size_t i) {
        ask(rewrites[i].d_key, rewrites[i].d_label, rewrites[i].d_prompt);
        return 0;
      },
      3);

  long long in = 0, out = 0;
  for (auto &[k, a] : answers.items())
  {
    in += a["usage"].value("input_tokens", 0);
    out += a["usage"].value("output_tokens", 0);
  }
  printf("%zu answers in %s, %lld input and %lld output tokens, %d failed\n", answers.size(), saved.c_str(), in, out,
         failures);
  return failures > 0;
}

int main(int argc, char **argv)
{
  return airec::safeMain("ask_all", [&] { return askAllQuestions(argc, argv); });
}
