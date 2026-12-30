// Compiles every test with plain clang++ and with the plugin and compares the
// program output. Also checks that rejects/ is untouched and folds/ is folded.
//   STDS="c++23"  OPTS="-O0 -O1 -O2 -O3"  CLANGXX=clang++-20  choose what to run
#include <algorithm>
#include <atomic>
#include <const-map-fold/tools/process.hpp>
#include <exception>
#include <print>
#include <sstream>
#include <thread>

using tools::fs::path;

namespace {

struct Job {
  path d_file; // relative to the tests directory
  std::string d_standard, d_level;
};

std::vector<std::string> words(const std::string &text)
{
  std::istringstream in(text);
  return {std::istream_iterator<std::string>(in), {}};
}

// The first lines of a text that contain a word.
std::string lines(const std::string &text, std::string_view word, int limit)
{
  std::istringstream in(text);
  std::string out;
  for (std::string line; limit > 0 && std::getline(in, line);)
  {
    if (line.contains(word))
    {
      out += "\n  " + line;
      --limit;
    }
  }
  return out;
}

int expected_folds(const path &tests, const Job &job)
{
  if (job.d_file.parent_path() == "rejects")
  {
    return 0;
  }
  constexpr std::string_view mark = "EXPECT-FOLDS: ";
  std::string text = tools::read_file(tests / job.d_file);
  size_t at = text.find(mark);
  return at == text.npos ? 1 : std::stoi(text.substr(at + mark.size()));
}

// Empty if the test passed, otherwise what went wrong.
std::string check(const path &tests, const path &dir, const Job &job)
{
  std::string stem = job.d_file.stem().string();
  std::string base = (dir / (stem + '-' + job.d_standard + '-' + job.d_level)).string();
  std::vector<std::string> args = {"-std=" + job.d_standard, job.d_level, (tests / job.d_file).string()};
  if (stem == "extern_fn")
  {
    args.push_back((tests / "helper.cpp").string());
  }
  if (stem == "int_map" || stem == "string_map")
  {
    args.push_back((tests / "main_stub.cpp").string());
  }

  auto build = [&](std::string compiler, const std::string &exe) {
    std::vector<std::string> command = {std::move(compiler)};
    command.insert(command.end(), args.begin(), args.end());
    command.insert(command.end(), {"-o", exe});
    return tools::run(command, exe + ".stdout", exe + ".log") == 0;
  };
  std::string plain = base + ".plain", folded = base + ".folded";
  if (!build(tools::env_or("CLANGXX", "clang++-20"), plain))
  {
    return "plain build failed" + lines(tools::read_file(plain + ".log"), "", 10);
  }
  if (!build((tools::own_directory() / "clang++-mapfold").string(), folded))
  {
    return "plugin build failed" + lines(tools::read_file(folded + ".log"), "", 10);
  }

  int plainCode = tools::run({plain}, plain + ".out", plain + ".err");
  int foldedCode = tools::run({folded}, folded + ".out", folded + ".err");
  std::string expected = tools::read_file(plain + ".out"), actual = tools::read_file(folded + ".out");
  if (plainCode != foldedCode)
  {
    return std::format("exit code {} became {}", plainCode, foldedCode);
  }
  if (expected != actual)
  {
    std::istringstream a(expected), b(actual);
    std::string x, y;
    int number = 0;
    do
    {
      ++number;
      x.clear(), y.clear();
      std::getline(a, x), std::getline(b, y);
    } while (x == y && a && b);
    return std::format("output differs at line {}\n  plain:  {}\n  plugin: {}", number, x, y);
  }
  std::string log = tools::read_file(folded + ".log");
  int got = tools::count(log, "constant data for"), want = expected_folds(tests, job);
  if (got != want)
  {
    return std::format("folded {} maps, expected {}", got, want) + lines(log, "remark", 10);
  }
  return "";
}

} // namespace

int main()
try
{
  setenv("MAPFOLD_REPORT", "1", 1);
  const path tests = path(MAPFOLD_SOURCE_DIR) / "tests";
  std::vector<path> files;
  for (const char *group : {"folds", "rejects"})
  {
    for (const auto &entry : tools::fs::directory_iterator(tests / group))
    {
      if (entry.path().extension() == ".cpp")
      {
        files.push_back(path(group) / entry.path().filename());
      }
    }
  }
  std::ranges::sort(files);
  std::vector<Job> jobs;
  for (const path &f : files)
  {
    for (const std::string &s : words(tools::env_or("STDS", "c++23")))
    {
      for (const std::string &o : words(tools::env_or("OPTS", "-O0 -O1 -O2 -O3")))
      {
        jobs.push_back({f, s, o});
      }
    }
  }

  tools::TempDir dir;
  std::vector<std::string> results(jobs.size());
  {
    std::atomic<size_t> next = 0;
    std::vector<std::jthread> workers;
    for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
    {
      workers.emplace_back([&] {
        for (size_t n; (n = next++) < jobs.size();)
        {
          try
          {
            results[n] = check(tests, dir.d_path, jobs[n]);
          }
          catch (const std::exception &e)
          {
            results[n] = e.what();
          }
        }
      });
    }
  }
  size_t failed = 0;
  for (size_t i = 0; i < jobs.size(); ++i)
  {
    if (!results[i].empty())
    {
      ++failed;
      std::println("FAIL {} {} {}: {}", jobs[i].d_file.string(), jobs[i].d_standard, jobs[i].d_level, results[i]);
    }
  }
  std::println("{} passed, {} failed", jobs.size() - failed, failed);
  return failed || jobs.empty();
}
catch (const std::exception &e)
{
  std::println(stderr, "run_tests: {}", e.what());
  return 2;
}
