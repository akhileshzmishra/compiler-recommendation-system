#pragma once

namespace mocheck {

/// Owns a file descriptor and closes it on destruction.
class Fd {
public:
  explicit Fd(int fd) : d_fd(fd) {}

  ~Fd() { reset(); }

  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;

  int get() const { return d_fd; }

  void reset();

private:
  int d_fd;
};

} // namespace mocheck
