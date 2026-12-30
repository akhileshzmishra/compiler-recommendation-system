#pragma once
#include <filesystem>

namespace mocheck {

/// A temporary directory, deleted with everything in it on destruction.
class TempDir {
public:
  TempDir();
  ~TempDir();
  TempDir(const TempDir &) = delete;
  TempDir &operator=(const TempDir &) = delete;

  const std::filesystem::path &path() const { return d_path; }

private:
  std::filesystem::path d_path;
};

} // namespace mocheck
