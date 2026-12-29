#pragma once

namespace mocheck {

/// Owns a file descriptor and closes it on destruction.
class Fd {
public:
  explicit Fd(int fd) : fd_(fd) {}

  ~Fd() { reset(); }

  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;

  int get() const { return fd_; }

  void reset();

private:
  int fd_;
};

} // namespace mocheck
