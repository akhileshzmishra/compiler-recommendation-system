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

inline std::string getenvOr(const char *Name, std::string Default)
{
  const char *V = getenv(Name);
  return V && *V ? V : Default;
}

inline std::string readFile(const fs::path &P)
{
  std::ifstream In(P, std::ios::binary);
  airec::throwRunTimeErrorIf(!In, [&] { return "cannot read " + P.string(); });
  return {std::istreambuf_iterator<char>(In), {}};
}

inline void writeFile(const fs::path &P, std::string_view Text)
{
  std::ofstream Out(P, std::ios::binary);
  Out << Text;
  airec::throwRunTimeErrorIf(!Out.flush(), [&] { return "cannot write " + P.string(); });
}

// One JSON object per line, as written by AIREC_REQUESTS.
inline std::vector<json> readJsonLines(const fs::path &P)
{
  std::istringstream In(readFile(P));
  std::vector<json> All;
  for (std::string Line; std::getline(In, Line);)
  {
    if (!Line.empty())
    {
      All.push_back(json::parse(Line));
    }
  }
  return All;
}

// A private directory that disappears with the object.
struct TempDir {
  fs::path Path;

  TempDir()
  {
    std::string T = (fs::temp_directory_path() / "airec-XXXXXX").string();
    airec::throwRunTimeErrorIf(!mkdtemp(T.data()), "cannot create a temporary directory");
    Path = T;
  }

  ~TempDir()
  {
    std::error_code E;
    fs::remove_all(Path, E);
  }

  TempDir(const TempDir &) = delete;

  fs::path operator/(std::string_view Name) const { return Path / Name; }
};

struct Result {
  int Code = 1; // exit status, or 128 + signal, or 124 after a timeout
  std::string Out, Err;
};

struct RunOptions {
  Env Extra = {};                                  // added to the current environment
  std::optional<std::string> Input = std::nullopt; // sent to stdin; otherwise stdin is empty when capturing
  bool Capture = true;                             // collect stdout and stderr, or pass them through
  int TimeoutSeconds = 0;                          // 0 waits for ever
};

inline Result run(const Args &Command, const RunOptions &O = {})
{
  Result R;
  TempDir T;
  posix_spawn_file_actions_t Files;
  posix_spawnattr_t Attr;
  posix_spawn_file_actions_init(&Files);
  posix_spawnattr_init(&Attr);
  // Files rather than pipes, so that a program with a lot of output cannot block.
  std::string In = O.Input ? (T / "in").string() : "/dev/null", Out = (T / "out").string(), Err = (T / "err").string();
  if (O.Input)
  {
    writeFile(In, *O.Input);
  }
  if (O.Input || O.Capture)
  {
    posix_spawn_file_actions_addopen(&Files, 0, In.c_str(), O_RDONLY, 0);
  }
  if (O.Capture)
  {
    posix_spawn_file_actions_addopen(&Files, 1, Out.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_addopen(&Files, 2, Err.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  }
  if (O.TimeoutSeconds)
  { // its own group, so that the children of the child stop as well
    posix_spawnattr_setflags(&Attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&Attr, 0);
  }
  Env All;
  for (char **E = environ; *E; E++)
  {
    if (const char *Eq = strchr(*E, '='))
    {
      All[std::string(*E, size_t(Eq - *E))] = Eq + 1;
    }
  }
  for (auto &[K, V] : O.Extra)
  {
    All[K] = V;
  }
  Args EnvText;
  for (auto &[K, V] : All)
  {
    EnvText.push_back(K + "=" + V);
  }
  std::vector<char *> Argv, Envp;
  for (auto &A : Command)
  {
    Argv.push_back(const_cast<char *>(A.c_str()));
  }
  for (auto &E : EnvText)
  {
    Envp.push_back(E.data());
  }
  Argv.push_back(nullptr);
  Envp.push_back(nullptr);
  pid_t Pid;
  int Failed = posix_spawnp(&Pid, Argv[0], &Files, &Attr, Argv.data(), Envp.data());
  posix_spawn_file_actions_destroy(&Files);
  posix_spawnattr_destroy(&Attr);
  if (Failed)
  {
    R.Code = 127;
    R.Err = "cannot run " + Command[0] + ": " + strerror(Failed);
    return R;
  }
  int Status = 0;
  bool TimedOut = false;
  if (!O.TimeoutSeconds)
  {
    while (waitpid(Pid, &Status, 0) < 0 && errno == EINTR)
    {
    }
  }
  else
  {
    auto End = std::chrono::steady_clock::now() + std::chrono::seconds(O.TimeoutSeconds);
    while (waitpid(Pid, &Status, WNOHANG) == 0)
    {
      if (std::chrono::steady_clock::now() > End)
      {
        TimedOut = true;
        kill(-Pid, SIGKILL);
        waitpid(Pid, &Status, 0);
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  R.Code = TimedOut ? 124 : WIFSIGNALED(Status) ? 128 + WTERMSIG(Status) : WEXITSTATUS(Status);
  if (O.Capture)
  {
    R.Out = readFile(Out);
    R.Err = readFile(Err);
    if (TimedOut)
    {
      R.Err += "\nTIMEOUT " + Command[0];
    }
  }
  return R;
}

// Runs Job(0) to Job(N - 1) on a few threads and returns the results in order.
template <class F> auto parallel(size_t N, F Job, unsigned Threads = 4)
{
  std::vector<decltype(Job(size_t{}))> Results(N);
  std::atomic<size_t> Next = 0;
  std::exception_ptr Error;
  std::mutex M;
  auto Work = [&] {
    for (size_t I; (I = Next++) < N;)
    {
      try
      {
        Results[I] = Job(I);
      }
      catch (...)
      {
        std::lock_guard Lock(M);
        if (!Error)
        {
          Error = std::current_exception();
        }
      }
    }
  };
  std::vector<std::thread> Pool;
  for (unsigned T = 0; T < Threads; T++)
  {
    Pool.emplace_back(Work);
  }
  for (auto &T : Pool)
  {
    T.join();
  }
  if (Error)
  {
    std::rethrow_exception(Error);
  }
  return Results;
}
