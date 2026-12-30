// One allocation in the interpreter's memory: a global, a heap or a stack object.
#pragma once
#include <cstdint>
#include <llvm/IR/GlobalValue.h>
#include <map>
#include <two-phase-opt/plugin/interpreter/MemoryAddress.h>
#include <vector>

namespace airec {

struct MemoryBlock {
  enum class Kind { Null, Global, Heap, Stack, Function };
  static constexpr int64_t d_pointerSize = 8;

  Kind d_kind = Kind::Heap;
  std::vector<uint8_t> d_bytes{};
  std::vector<char> d_isInitialized{};           // per byte: 0 = never written
  std::map<int64_t, MemoryAddress> d_pointers{}; // 8-byte slots that hold a non-null pointer, by offset
  llvm::GlobalValue *d_global = nullptr;
  bool d_isFreed = false;
  bool d_isWritable = false; // only matters for globals

  uint64_t size() const { return d_bytes.size(); }
};

} // namespace airec
