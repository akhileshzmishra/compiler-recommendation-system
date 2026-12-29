// Small helpers shared by the command line tools and the tests: files, temporary
// directories and child processes. POSIX only.
#pragma once
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <spawn.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <two-phase-opt/common/ThrowRunTimeErrorIf.h>
#include <unistd.h>
#include <vector>

extern char **environ;
namespace fs = std::filesystem;
using json = nlohmann::ordered_json;
using Env = std::map<std::string, std::string>;
using Args = std::vector<std::string>;

inline std::string getenvOr(const char *name, std::string fallback)
{
  const char *v = getenv(name);
  return v && *v ? v : fallback;
}

inline std::string readFile(const fs::path &p)
{
  std::ifstream in(p, std::ios::binary);
  airec::throwRunTimeErrorIf(!in, [&] { return "cannot read " + p.string(); });
  return {std::istreambuf_iterator<char>(in), {}};
}

inline void writeFile(const fs::path &p, std::string_view text)
{
  std::ofstream out(p, std::ios::binary);
  out << text;
  airec::throwRunTimeErrorIf(!out.flush(), [&] { return "cannot write " + p.string(); });
}

// One JSON object per line, as written by AIREC_REQUESTS.
inline std::vector<json> readJsonLines(const fs::path &p)
{
  std::istringstream in(readFile(p));
  std::vector<json> all;
  for (std::string line; std::getline(in, line);)
  {
    if (!line.empty())
    {
      all.push_back(json::parse(line));
    }
  }
  return all;
}

// A private directory that disappears with the object.
struct TempDir {
  fs::path d_path;

  TempDir()
  {
    std::string t = (fs::temp_directory_path() / "airec-XXXXXX").string();
    airec::throwRunTimeErrorIf(!mkdtemp(t.data()), "cannot create a temporary directory");
    d_path = t;
  }

  ~TempDir()
  {
    std::error_code e;
    fs::remove_all(d_path, e);
  }

  TempDir(const TempDir &) = delete;

  fs::path operator/(std::string_view name) const { return d_path / name; }
};

struct Result {
  int d_code = 1; // exit status, or 128 + signal, or 124 after a timeout
  std::string d_out, d_err;
};

struct RunOptions {
  Env d_extra = {};                                  // added to the current environment
  std::optional<std::string> d_input = std::nullopt; // sent to stdin; otherwise stdin is empty when capturing
  bool d_capture = true;                             // collect stdout and stderr, or pass them through
  int d_timeoutSeconds = 0;                          // 0 waits for ever
};

inline Result run(const Args &command, const RunOptions &o = {})
{
  Result r;
  TempDir t;
  posix_spawn_file_actions_t files;
  posix_spawnattr_t attr;
  posix_spawn_file_actions_init(&files);
  posix_spawnattr_init(&attr);
  // Files rather than pipes, so that a program with a lot of output cannot block.
  std::string in = o.d_input ? (t / "in").string() : "/dev/null", out = (t / "out").string(),
              err = (t / "err").string();
  if (o.d_input)
  {
    writeFile(in, *o.d_input);
  }
  if (o.d_input || o.d_capture)
  {
    posix_spawn_file_actions_addopen(&files, 0, in.c_str(), O_RDONLY, 0);
  }
  if (o.d_capture)
  {
    posix_spawn_file_actions_addopen(&files, 1, out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_addopen(&files, 2, err.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  }
  if (o.d_timeoutSeconds)
  { // its own group, so that the children of the child stop as well
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
  }
  Env all;
  for (char **e = environ; *e; e++)
  {
    if (const char *eq = strchr(*e, '='))
    {
      all[std::string(*e, size_t(eq - *e))] = eq + 1;
    }
  }
  for (auto &[k, v] : o.d_extra)
  {
    all[k] = v;
  }
  Args envText;
  for (auto &[k, v] : all)
  {
    envText.push_back(k + "=" + v);
  }
  std::vector<char *> argv, envp;
  for (auto &a : command)
  {
    argv.push_back(const_cast<char *>(a.c_str()));
  }
  for (auto &e : envText)
  {
    envp.push_back(e.data());
  }
  argv.push_back(nullptr);
  envp.push_back(nullptr);
  pid_t pid;
  int failed = posix_spawnp(&pid, argv[0], &files, &attr, argv.data(), envp.data());
  posix_spawn_file_actions_destroy(&files);
  posix_spawnattr_destroy(&attr);
  if (failed)
  {
    r.d_code = 127;
    r.d_err = "cannot run " + command[0] + ": " + strerror(failed);
    return r;
  }
  int status = 0;
  bool timedOut = false;
  if (!o.d_timeoutSeconds)
  {
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
    {
    }
  }
  else
  {
    auto end = std::chrono::steady_clock::now() + std::chrono::seconds(o.d_timeoutSeconds);
    while (waitpid(pid, &status, WNOHANG) == 0)
    {
      if (std::chrono::steady_clock::now() > end)
      {
        timedOut = true;
        kill(-pid, SIGKILL);
        waitpid(pid, &status, 0);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  r.d_code = timedOut ? 124 : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
  if (o.d_capture)
  {
    r.d_out = readFile(out);
    r.d_err = readFile(err);
    if (timedOut)
    {
      r.d_err += "\nTIMEOUT " + command[0];
    }
  }
  return r;
}

// Runs job(0) to job(n - 1) on a few threads and returns the results in order.
template <class F> auto parallel(size_t n, F job, unsigned threads = 4)
{
  std::vector<decltype(job(size_t{}))> results(n);
  std::atomic<size_t> next = 0;
  std::exception_ptr error;
  std::mutex m;
  auto work = [&] {
    for (size_t i; (i = next++) < n;)
    {
      try
      {
        results[i] = job(i);
      }
      catch (...)
      {
        std::lock_guard lock(m);
        if (!error)
        {
          error = std::current_exception();
        }
      }
    }
  };
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < threads; t++)
  {
    pool.emplace_back(work);
  }
  for (auto &t : pool)
  {
    t.join();
  }
  if (error)
  {
    std::rethrow_exception(error);
  }
  return results;
}
