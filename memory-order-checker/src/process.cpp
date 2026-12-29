#include <memory-order-checker/src/process.h>

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <memory-order-checker/src/fd.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

extern char **environ;

namespace mocheck {

void Fd::reset()
{
  if (d_fd >= 0)
  {
    close(std::exchange(d_fd, -1));
  }
}

namespace {

/// Read until end of file. Returns false if the deadline passes first.
bool read_all(int fd, std::chrono::steady_clock::time_point deadline, std::string &out)
{
  std::array<char, 65536> buffer;
  for (;;)
  {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0)
    {
      return false;
    }
    pollfd p{.fd = fd, .events = POLLIN, .revents = 0};
    const int ready = poll(&p, 1, static_cast<int>(left.count()));
    if (ready == 0 || (ready < 0 && errno == EINTR))
    {
      continue;
    }
    const ssize_t n = read(fd, buffer.data(), buffer.size());
    if (n < 0 && errno == EINTR)
    {
      continue;
    }
    if (n <= 0)
    {
      return true;
    }
    out.append(buffer.data(), static_cast<std::size_t>(n));
  }
}

} // namespace

ProcessResult run_process(const std::vector<std::string> &argv, std::chrono::seconds timeout)
{
  using End = ProcessResult::End;
  const auto deadline = std::chrono::steady_clock::now() + timeout;

  std::array<int, 2> ends;
  if (pipe2(ends.data(), O_CLOEXEC) != 0)
  {
    return {End::not_started, errno, {}};
  }
  Fd reader(ends[0]), writer(ends[1]);

  std::vector<char *> args;
  for (const auto &a : argv)
  {
    args.push_back(const_cast<char *>(a.c_str()));
  }
  args.push_back(nullptr);

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, writer.get(), STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, writer.get(), STDERR_FILENO);
  pid_t pid = 0;
  const int error = posix_spawnp(&pid, args[0], &actions, nullptr, args.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  if (error != 0)
  {
    return {End::not_started, error, {}};
  }
  writer.reset();

  ProcessResult result;
  const bool finished = read_all(reader.get(), deadline, result.d_output);
  if (!finished)
  {
    kill(pid, SIGKILL);
  }
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
  {
  }
  if (!finished)
  {
    result.d_end = End::timed_out;
  }
  else if (WIFSIGNALED(status))
  {
    result.d_end = End::signalled, result.d_code = WTERMSIG(status);
  }
  else
  {
    result.d_end = End::exited, result.d_code = WEXITSTATUS(status);
  }
  return result;
}

std::string shell_quote(const std::string &arg)
{
  std::string out = "'";
  for (char c : arg)
  {
    if (c == '\'')
    {
      out += "'\\''";
    }
    else
    {
      out += c;
    }
  }
  return out + "'";
}

std::string env_or(const char *name, std::string fallback)
{
  const char *value = std::getenv(name);
  return value ? value : std::move(fallback);
}

} // namespace mocheck
