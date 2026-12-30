// Small helpers for running other programs without a shell.
#pragma once
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace tools {
namespace fs = std::filesystem;

// An unset and an empty variable both give the fallback.
inline std::string env_or(const char *name, std::string fallback)
{
  const char *v = std::getenv(name);
  return v && *v ? v : fallback;
}

inline fs::path own_directory() { return fs::read_symlink("/proc/self/exe").parent_path(); }

inline std::vector<char *> c_argv(std::vector<std::string> &args)
{
  std::vector<char *> out;
  for (auto &a : args)
  {
    out.push_back(a.data());
  }
  out.push_back(nullptr);
  return out;
}

// Runs a program with its output sent to files. Returns the exit code, or
// 128 + signal number if it was killed.
inline int run(std::vector<std::string> args, const fs::path &out, const fs::path &err)
{
  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  constexpr int flags = O_WRONLY | O_CREAT | O_TRUNC;
  posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, out.c_str(), flags, 0600);
  posix_spawn_file_actions_addopen(&files, STDERR_FILENO, err.c_str(), flags, 0600);
  pid_t pid;
  int error = posix_spawnp(&pid, args[0].c_str(), &files, nullptr, c_argv(args).data(), environ);
  posix_spawn_file_actions_destroy(&files);
  if (error)
  {
    throw std::system_error(error, std::generic_category(), "cannot start " + args[0]);
  }
  int status;
  while (waitpid(pid, &status, 0) < 0)
  {
    if (errno != EINTR)
    {
      throw std::system_error(errno, std::generic_category(), "waitpid");
    }
  }
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

inline std::string read_file(const fs::path &p)
{
  std::ifstream in(p, std::ios::binary);
  if (!in)
  {
    throw std::runtime_error("cannot read " + p.string());
  }
  return {std::istreambuf_iterator<char>(in), {}};
}

inline int count(std::string_view text, std::string_view word)
{
  int n = 0;
  for (size_t at = 0; (at = text.find(word, at)) != text.npos; at += word.size())
  {
    ++n;
  }
  return n;
}

// A new directory, deleted with its contents at the end of the scope.
class TempDir {
public:
  TempDir()
  {
    std::string name = (fs::temp_directory_path() / "mapfold-XXXXXX").string();
    if (!mkdtemp(name.data()))
    {
      throw std::system_error(errno, std::generic_category(), "mkdtemp");
    }
    d_path = name;
  }

  ~TempDir()
  {
    std::error_code ignored;
    fs::remove_all(d_path, ignored);
  }

  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;
  fs::path d_path;
};

} // namespace tools
