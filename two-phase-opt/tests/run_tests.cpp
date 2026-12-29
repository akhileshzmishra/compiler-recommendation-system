// Compiles every case with and without the plugin and compares what it prints.
//   safe:           the listed number of changes must be applied, and the output must not change
//   freeze, advice: nothing may be applied, and the output must not change
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/tests/compare.h>

struct Job {
  std::string d_kind;
  size_t d_index;
  std::string d_name, d_level;
};

struct Verdict {
  std::string d_error, d_reason;
};

// The last thing the plugin said, without its prefix.
static std::string lastReason(const std::string &log)
{
  std::string last;
  std::istringstream in(log);
  for (std::string l; std::getline(in, l);)
  {
    if (l.starts_with("recommend: ") || l.starts_with("apply: "))
    {
      last = l.substr(l.find(": ") + 2);
      if (last.starts_with("rejected "))
      {
        last = last.substr(9);
      }
    }
  }
  return last;
}

static Verdict check(const Job &j)
{
  TempDir d;
  fs::path source = d / "t.cpp";
  Env e;
  int expected = 0;
  if (j.d_kind == "safe")
  {
    expected = safeCases[j.d_index].d_applied;
    source = cases / (j.d_name + ".cpp");
    fs::path a = cases / (j.d_name + ".airec");
    if (fs::exists(a))
    {
      e = {{"AIREC_RECS", (a / "recs.json").string()}, {"AIREC_REWRITE_DIR", a.string()}};
    }
    else
    {
      e = {{"AIREC_TRY_ALL", "1"}};
    }
  }
  else if (j.d_kind == "freeze")
  {
    writeFile(source, std::string(includes) + freezeCases[j.d_index].d_program);
    e = {{"AIREC_TRY_ALL", "1"}};
  }
  else
  {
    const AdviceCase &c = adviceCases[j.d_index];
    writeFile(source, std::format("{}{}\nint main(){{{}}}\n", includes, c.d_function, c.d_main));
    quiet(withPlugin(binDir, {"-std=c++23", "-fsyntax-only", source.string()}),
          {{"AIREC_REQUESTS", (d / "requests").string()}});
    json rec;
    for (json &r : readJsonLines(d / "requests"))
    {
      if (r["name"] == "f")
      {
        rec = {{"symbol", r["symbol"]}, {"source_hash", r["source_hash"]}};
        break;
      }
    }
    if (rec.is_null())
    {
      return {"the recommend phase did not describe the function", ""};
    }
    rec.update(json::parse(c.d_advice));
    writeFile(d / "recs.json", json::array({rec}).dump());
    if (c.d_ir)
    {
      writeFile(d / (rec["symbol"].get<std::string>() + ".ll"), c.d_ir);
    }
    e = {{"AIREC_RECS", (d / "recs.json").string()}, {"AIREC_REWRITE_DIR", d.d_path.string()}};
  }
  Comparison r = both(source, d, e, j.d_level);
  if (r.d_error.empty() && r.applied() != expected)
  {
    r.d_error = j.d_kind == "safe" ? std::format("applied {}, expected {}\n{}", r.applied(), expected, r.d_log)
                                   : "ACCEPTED: " + r.d_log;
  }
  return {r.d_error, lastReason(r.d_log)};
}

int main(int argc, char **argv)
{
  binDir = selfDir(argv[0]);
  bool verbose = argc > 1 && std::string_view(argv[1]) == "-v";
  std::vector<Job> jobs;
  for (const char *level : {"-O1", "-O2", "-O3"})
  {
    auto add = [&](const char *kind, auto &table) {
      for (size_t i = 0; i < std::size(table); i++)
      {
        jobs.push_back({kind, i, table[i].d_name, level});
      }
    };
    add("safe", safeCases);
    add("freeze", freezeCases);
    add("advice", adviceCases);
  }
  auto verdicts = parallel(jobs.size(), [&](size_t i) {
    return airec::safeExecute([&] { return check(jobs[i]); },
                              [](const std::exception &e) { return Verdict{e.what(), ""}; });
  });
  size_t bad = 0;
  for (size_t i = 0; i < jobs.size(); i++)
  {
    const Job &j = jobs[i];
    const Verdict &v = verdicts[i];
    if (!v.d_error.empty())
    {
      bad++;
      printf("FAIL %s/%s %s: %s\n", j.d_kind.c_str(), j.d_name.c_str(), j.d_level.c_str(), v.d_error.c_str());
    }
    else if (verbose && j.d_level == "-O2" && j.d_kind != "safe")
    {
      printf("ok   %s/%s: %s\n", j.d_kind.c_str(), j.d_name.c_str(),
             v.d_reason.empty() ? "left alone" : v.d_reason.c_str());
    }
  }
  printf("%zu of %zu passed\n", jobs.size() - bad, jobs.size());
  return bad > 0;
}
