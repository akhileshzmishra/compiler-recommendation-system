// An address inside the interpreter's memory.
#pragma once
#include <cstdint>
#include <tuple>

namespace airec {

struct MemoryAddress {
  int d_block = 0; // 0 is null
  int64_t d_offset = 0;

  bool isNull() const { return d_block == 0; }

  MemoryAddress advancedBy(int64_t distance) const { return {d_block, d_offset + distance}; }

  bool operator<(const MemoryAddress &other) const
  {
    return std::tie(d_block, d_offset) < std::tie(other.d_block, other.d_offset);
  }

  bool operator==(const MemoryAddress &other) const { return d_block == other.d_block && d_offset == other.d_offset; }
};

} // namespace airec
