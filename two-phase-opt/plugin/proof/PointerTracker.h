// Follows every pointer into a start-up object. Used by ProofUtil::whyMutable.
#pragma once
#include <cstdint>
#include <llvm/IR/InstrTypes.h>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <two-phase-opt/plugin/interpreter/MemoryAddress.h>
#include <two-phase-opt/plugin/interpreter/MemoryBlock.h>
#include <utility>
#include <vector>

namespace airec {

// Where a pointer can point inside one memory block: d_offset, and if d_stride
// is not 0, also every multiple of d_stride before and after it.
struct PointerTarget {
  int d_block = 0;
  int64_t d_offset = 0;
  int64_t d_stride = 0;

  bool operator==(const PointerTarget &other) const
  {
    return d_block == other.d_block && d_offset == other.d_offset && d_stride == other.d_stride;
  }

  bool operator<(const PointerTarget &other) const
  {
    return std::tie(d_block, d_offset, d_stride) < std::tie(other.d_block, other.d_offset, other.d_stride);
  }
};

struct PointerInfo {
  std::set<PointerTarget> d_targets{};
  bool d_isFromObject = false; // obtained from the object itself, not from a caller
};

class PointerTracker {
public:
  PointerTracker(llvm::GlobalVariable *object, llvm::Function *initializer, const std::vector<MemoryBlock> &memory);

  // Follows every pointer to the object, which is in block rootBlock. On
  // failure, failureReason() says how the object could change.
  bool run(int rootBlock);

  const std::string &failureReason() const { return d_failureReason; }

  // Functions the proof relies on that another file may replace with its own copy.
  const std::set<llvm::Function *> &replaceableFunctions() const { return d_replaceableFunctions; }

private:
  llvm::GlobalVariable *d_object = nullptr;
  llvm::Function *d_initializer = nullptr;
  const std::vector<MemoryBlock> &d_memory;
  const llvm::DataLayout &d_dataLayout;
  std::map<llvm::Value *, PointerInfo> d_knownPointers{};
  std::vector<llvm::Value *> d_pending{};
  size_t d_trackedTargets = 0;
  std::string d_failureReason{};
  std::map<llvm::Function *, PointerInfo> d_returnedPointers{};
  std::set<std::pair<llvm::CallBase *, bool>> d_followedCalls{}; // and whether the argument is from the object
  std::set<llvm::Function *> d_replaceableFunctions{};

  bool fail(const llvm::Twine &reason, llvm::Value *location = nullptr);
  void addTargets(llvm::Value *pointer, const std::set<PointerTarget> &targets, bool isFromObject);
  bool belongsToObject(int blockIndex) const;
  std::set<PointerTarget> allPointersInObject() const;
  bool followUses(llvm::Value *pointer, const PointerInfo &info);
  bool followCall(llvm::CallBase &call, llvm::Use &argumentUse, const PointerInfo &info);

  // Calls visit(pointer) for each stored pointer that a read of readSize bytes at target overlaps.
  template <class Visitor> void visitStoredPointers(const PointerTarget &target, uint64_t readSize, Visitor visit) const
  {
    const int64_t pointerSize = MemoryBlock::d_pointerSize, size = int64_t(readSize), stride = target.d_stride;
    for (auto &[slotOffset, storedPointer] : d_memory[target.d_block].d_pointers)
    {
      int64_t distance = slotOffset - target.d_offset;
      bool overlaps = false;
      if (stride == 0)
      {
        overlaps = distance > -pointerSize && distance < size;
      }
      else
      {
        int64_t remainder = ((distance % stride) + stride) % stride;
        overlaps = remainder < size || remainder > stride - pointerSize;
      }
      if (overlaps)
      {
        visit(storedPointer);
      }
    }
  }
};

} // namespace airec
