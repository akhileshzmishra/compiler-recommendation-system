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

static fs::path binDir;

struct Library {
  std::string d_name;
  Args d_includes, d_flags;
};

static const std::vector<Library> libraries = {{"box2d", {"include", "src"}, {}},
                                               {"double-conversion", {"."}, {}},
                                               {"leveldb", {".", "include"}, {"-DLEVELDB_PLATFORM_POSIX=1"}},
                                               {"libjsoncpp", {"include"}, {}},
                                               {"pugixml", {"src"}, {}},
                                               {"re2", {"."}, {}},
                                               {"snappy", {"."}, {}},
                                               {"tinyxml2", {"."}, {}},
                                               {"woff2", {"include", "src"}, {}}};

struct Outcome {
  std::map<std::string, std::string> d_applied, d_rejected;
}; // symbol -> reason

static Outcome readReport(const std::string &log)
{
  Outcome o;
  std::istringstream in(log);
  static const std::regex line("apply: (applied|rejected) ([^:]+): (.*)"), stale("recommend: ([^:]+): (ignored.*)");
  std::smatch m;
  for (std::string l; std::getline(in, l);)
  {
    if (std::regex_match(l, m, line))
    {
      (m[1] == "applied" ? o.d_applied : o.d_rejected)[m[2]] = m[3];
    }
    else if (std::regex_match(l, m, stale))
    {
      o.d_rejected[m[1]] = m[2];
    }
  }
  return o;
}

static Args compile(const json &file, const Args &more)
{
  return withPlugin(binDir, file["flags"].get<Args>() + more + Args{file["path"].get<std::string>()});
}

static bool skipped(const std::string &path)
{
  std::string p = path;
  std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) { return tolower(c); });
  for (const char *w : {"test", "fuzz", "example", "bench", "/extern/"})
  {
    if (p.find(w) != std::string::npos)
    {
      return true;
    }
  }
  return false;
}

// Every file that compiles alone, ranked by functions defined in it: the first of each library, then the largest left.
static json pick(const fs::path &sources, const fs::path &work)
{
  std::vector<json> all;
  for (const Library &l : libraries)
  {
    Args flags{"-std=c++23", "-O2", "-w"};
    for (auto &i : l.d_includes)
    {
      flags.push_back("-I" + (sources / l.d_name / i).string());
    }
    if (fs::path generated = work / "generated" / l.d_name; fs::exists(generated))
    {
      flags.push_back("-I" + generated.string());
    }
    std::vector<std::string> paths;
    for (auto &e : fs::recursive_directory_iterator(sources / l.d_name))
    {
      if (std::string x = e.path().extension();
          e.is_regular_file() && (x == ".cc" || x == ".cpp") && !skipped(fs::relative(e.path(), sources)))
      {
        paths.push_back(e.path());
      }
    }
    std::sort(paths.begin(), paths.end());
    for (auto &p : paths)
    {
      all.push_back({{"library", l.d_name},
                     {"name", fs::relative(p, sources).string()},
                     {"path", p},
                     {"flags", flags + l.d_flags}});
    }
  }
  auto counts = parallel(all.size(), [&](size_t i) {
    TempDir t;
    if (run(compile(all[i], {"-fsyntax-only"}),
            {.d_extra = {{"AIREC_REQUESTS", (t / "r").string()}}, .d_timeoutSeconds = 60})
            .d_code)
    {
      return -1;
    }
    int n = 0;
    for (auto &r : readJsonLines(t / "r"))
    {
      n += r["is"] == "function";
    }
    return n;
  });
  std::vector<size_t> order;
  for (size_t i = 0; i < all.size(); i++)
  {
    if (counts[i] >= 0)
    {
      order.push_back(i);
    }
  }
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return counts[a] > counts[b]; });
  json picked = json::array();
  std::set<std::string> seen;
  std::vector<size_t> rest;
  for (size_t i : order)
  {
    (seen.insert(all[i]["library"]).second ? (void)picked.push_back(all[i]) : rest.push_back(i));
  }
  for (size_t i = 0; i < rest.size() && picked.size() < 10; i++)
  {
    picked.push_back(all[rest[i]]);
  }
  return picked;
}

// What can be suggested without a model: a table for every function of one byte,
// and the most common constant argument seen at calls in the same file.
static json simpleRules(const std::vector<json> &facts)
{
  static const std::map<std::string, std::pair<int, int>> bytes = {
      {"uint8_t", {0, 255}}, {"unsigned char", {0, 255}}, {"uint8", {0, 255}},          {"_Bool", {0, 1}},
      {"bool", {0, 1}},      {"char", {-128, 127}},       {"signed char", {-128, 127}}, {"int8_t", {-128, 127}}};
  json rules = json::array();
  for (const json &f : facts)
  {
    if (f["is"] != "function")
    {
      continue;
    }
    std::string type = f["type"];
    std::string parameter = std::regex_replace(type.substr(type.find('(') + 1, type.rfind(')') - type.find('(') - 1),
                                               std::regex("\\bconst\\b| "), "");
    if (parameter == "unsignedchar" || parameter == "signedchar")
    {
      parameter.insert(parameter.find("char"), " ");
    }
    json rule{{"symbol", f["symbol"]}, {"source_hash", f["source_hash"]}};
    if (auto b = bytes.find(parameter); b != bytes.end())
    {
      rule.update({{"kind", "table"}, {"lo", b->second.first}, {"hi", b->second.second}});
      rules.push_back(rule);
      continue;
    }
    int most = 0;
    if (f.contains("constant_arguments"))
    {
      for (auto &[index, values] : f["constant_arguments"].items())
      {
        for (auto &[value, times] : values.items())
        {
          if (times.get<int>() > most)
          {
            most = times;
            rule.update({{"kind", "specialize"}, {"param", std::stoi(index)}, {"value", std::stoll(value)}});
          }
        }
      }
    }
    if (most)
    {
      rules.push_back(rule);
    }
  }
  return rules;
}

// The IR of the functions that a rewrite could be proven for: whole numbers in and out, no memory, no calls.
static json rewritable(const json &file, const std::vector<json> &facts)
{
  TempDir t;
  json recs = json::array();
  for (const json &f : facts)
  {
    if (f["is"] == "function")
    {
      recs.push_back({{"symbol", f["symbol"]}, {"source_hash", f["source_hash"]}, {"kind", "rewrite"}});
    }
  }
  writeFile(t / "recs.json", recs.dump());
  fs::create_directory(t / "ir");
  Result r =
      run(compile(file, {"-c", "-o", "/dev/null"}),
          {.d_extra = {{"AIREC_RECS", (t / "recs.json").string()}, {"AIREC_REWRITE_REQUESTS", (t / "ir").string()}}});
  airec::throwRunTimeErrorIf(r.d_code != 0, r.d_err);
  static const std::regex memory("\\b(load|store|alloca|invoke|ptr|float|double)\\b"), call("call (?!.*@llvm\\.)");
  json out = json::object();
  std::map<std::string, std::string> sorted;
  for (auto &e : fs::directory_iterator(t / "ir"))
  {
    std::string text = readFile(e.path()), symbol = e.path().filename();
    symbol.resize(symbol.size() - strlen(".req.ll"));
    text.erase(0, text.find('\n') + 1); // the idea line, empty here
    size_t at = text.find("define ");
    std::string body = text.substr(at), head = body.substr(0, body.find('\n'));
    if (std::regex_search(head, memory) || head.find(" void @") != std::string::npos ||
        head.find("()") != std::string::npos)
    {
      continue;
    }
    bool bad = false;
    std::istringstream in(body);
    for (std::string l; !bad && std::getline(in, l);)
    {
      bad = std::regex_search(l, memory) || std::regex_search(l, call);
    }
    if (!bad)
    {
      sorted[symbol] = text;
    }
  }
  for (auto &[s, x] : sorted)
  {
    out[s] = x;
  }
  return out;
}

static fs::path folder(const fs::path &work, size_t i) { return work / std::format("file{:02}", i); }

static int prepare(const fs::path &sources, const fs::path &work)
{
  fs::create_directories(work);
  json files = pick(sources, work);
  writeFile(work / "files.json", files.dump(1) + "\n");

  struct Prepared {
    json d_question;
    Outcome d_rules;
    size_t d_tried = 0;
  };

  auto done = parallel(files.size(), [&](size_t i) {
    const json &f = files[i];
    fs::path d = folder(work, i);
    fs::create_directories(d);
    Result described =
        run(compile(f, {"-fsyntax-only"}), {.d_extra = {{"AIREC_REQUESTS", (d / "facts.jsonl").string()}}});
    airec::throwRunTimeErrorIf(described.d_code != 0, described.d_err);
    auto facts = readJsonLines(d / "facts.jsonl");
    Prepared p;
    p.d_question = {{"name", f["name"]}, {"facts", readFile(d / "facts.jsonl")}, {"ir", rewritable(f, facts)}};
    json rules = simpleRules(facts);
    p.d_tried = rules.size();
    writeFile(d / "rules.json", rules.dump(1) + "\n");
    Result r =
        run(compile(f, {"-c", "-o", (d / "rules.o").string()}),
            {.d_extra = {{"AIREC_REPORT", "1"}, {"AIREC_TRY_ALL", "1"}, {"AIREC_RECS", (d / "rules.json").string()}}});
    airec::throwRunTimeErrorIf(r.d_code != 0, r.d_err);
    writeFile(d / "rules.log", r.d_err);
    p.d_rules = readReport(r.d_err);
    return p;
  });
  json questions{{"files", json::array()}};
  size_t total = 0;
  for (size_t i = 0; i < files.size(); i++)
  {
    const Prepared &p = done[i];
    questions["files"].push_back(p.d_question);
    total += p.d_rules.d_applied.size();
    printf("%-48s %4zu KB of facts, %2zu rewritable, %2zu rules tried, %2zu accepted\n",
           files[i]["name"].get<std::string>().c_str(),
           p.d_question["facts"].get_ref<const std::string &>().size() / 1024, p.d_question["ir"].size(), p.d_tried,
           p.d_rules.d_applied.size());
    for (auto &[s, why] : p.d_rules.d_applied)
    {
      printf("    %s: %s\n", s.c_str(), why.c_str());
    }
  }
  writeFile(work / "questions.json", questions.dump() + "\n");
  printf("%zu changes accepted without a model\n", total);
  return 0;
}

static int evaluate(const fs::path &work, const fs::path &answerFile)
{
  const json files = json::parse(readFile(work / "files.json")), answers = json::parse(readFile(answerFile));

  struct Checked {
    Outcome d_model;
    std::string d_problem;
    size_t d_recommended = 0;
  };

  auto done = parallel(files.size(), [&](size_t i) {
    Checked c;
    std::string name = files[i]["name"];
    if (!answers.contains("recommend/" + name))
    {
      return c.d_problem = "no answer", c;
    }
    json recs = json::parse(stripFence(answers["recommend/" + name]["text"]), nullptr, false);
    if (!recs.is_array())
    {
      return c.d_problem = "the answer is not a JSON array", c;
    }
    c.d_recommended = recs.size();
    fs::path d = folder(work, i) / "model";
    fs::create_directories(d);
    writeFile(d / "recs.json", recs.dump(1) + "\n");
    std::string prefix = "rewrite/" + name + "/";
    for (auto &[k, a] : answers.items())
    {
      if (k.starts_with(prefix) && k.find('/', prefix.size()) == std::string::npos)
      {
        writeFile(d / (k.substr(prefix.size()) + ".ll"), stripFence(a["text"]));
      }
    }
    Result r = run(compile(files[i], {"-c", "-o", (d / "model.o").string()}),
                   {.d_extra = {{"AIREC_REPORT", "1"},
                                {"AIREC_RECS", (d / "recs.json").string()},
                                {"AIREC_REWRITE_DIR", d.string()}}});
    writeFile(d / "model.log", r.d_err);
    if (r.d_code)
    {
      c.d_problem = "THE COMPILER FAILED, see " + (d / "model.log").string();
    }
    c.d_model = readReport(r.d_err);
    return c;
  });
  size_t beyond = 0;
  for (size_t i = 0; i < files.size(); i++)
  {
    Outcome rules = readReport(readFile(folder(work, i) / "rules.log"));
    const Checked &c = done[i];
    printf("%s: %zu recommended, %zu accepted, %zu rejected%s%s\n", files[i]["name"].get<std::string>().c_str(),
           c.d_recommended, c.d_model.d_applied.size(), c.d_model.d_rejected.size(), c.d_problem.empty() ? "" : ", ",
           c.d_problem.c_str());
    for (auto &[s, why] : c.d_model.d_applied)
    {
      bool isNew = !rules.d_applied.contains(s);
      beyond += isNew;
      printf("    %s %s: %s\n", isNew ? "NEW " : "same", s.c_str(), why.c_str());
    }
    for (auto &[s, why] : c.d_model.d_rejected)
    {
      printf("    no   %s: %s\n", s.c_str(), why.c_str());
    }
  }
  printf("%zu accepted changes that the simple rules did not find\n", beyond);
  return 0;
}

static int runExperiment(int argc, char **argv)
{
  binDir = selfDir(argv[0]);
  std::string step = argc == 4 ? argv[1] : "";
  if (step == "prepare")
  {
    return prepare(fs::absolute(argv[2]), fs::absolute(argv[3]));
  }
  if (step == "evaluate")
  {
    return evaluate(fs::absolute(argv[2]), argv[3]);
  }
  fprintf(stderr, "oss prepare SOURCES WORK\noss evaluate WORK ANSWERS\n");
  return 1;
}

int main(int argc, char **argv)
{
  return airec::safeMain("oss", [&] { return runExperiment(argc, argv); });
}
