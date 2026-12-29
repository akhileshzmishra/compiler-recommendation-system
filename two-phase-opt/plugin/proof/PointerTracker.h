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

  bool operator==(const PointerTarget &Other) const
  {
    return d_block == Other.d_block && d_offset == Other.d_offset && d_stride == Other.d_stride;
  }

  bool operator<(const PointerTarget &Other) const
  {
    return std::tie(d_block, d_offset, d_stride) < std::tie(Other.d_block, Other.d_offset, Other.d_stride);
  }
};

struct PointerInfo {
  std::set<PointerTarget> d_targets{};
  bool d_isFromObject = false; // obtained from the object itself, not from a caller
};

class PointerTracker {
public:
  PointerTracker(llvm::GlobalVariable *Object, llvm::Function *Initializer, const std::vector<MemoryBlock> &Memory);

  // Follows every pointer to the object, which is in block RootBlock. On
  // failure, failureReason() says how the object could change.
  bool run(int RootBlock);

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

  bool fail(const llvm::Twine &Reason, llvm::Value *Location = nullptr);
  void addTargets(llvm::Value *Pointer, const std::set<PointerTarget> &Targets, bool IsFromObject);
  bool belongsToObject(int BlockIndex) const;
  std::set<PointerTarget> allPointersInObject() const;
  bool followUses(llvm::Value *Pointer, const PointerInfo &Info);
  bool followCall(llvm::CallBase &Call, llvm::Use &ArgumentUse, const PointerInfo &Info);

  // Calls Visit(pointer) for each stored pointer that a read of ReadSize bytes at Target overlaps.
  template <class Visitor> void visitStoredPointers(const PointerTarget &Target, uint64_t ReadSize, Visitor Visit) const
  {
    const int64_t PointerSize = MemoryBlock::PointerSize, Size = int64_t(ReadSize), Stride = Target.d_stride;
    for (auto &[SlotOffset, StoredPointer] : d_memory[Target.d_block].d_pointers)
    {
      int64_t Distance = SlotOffset - Target.d_offset;
      bool Overlaps = false;
      if (Stride == 0)
      {
        Overlaps = Distance > -PointerSize && Distance < Size;
      }
      else
      {
        int64_t Remainder = ((Distance % Stride) + Stride) % Stride;
        Overlaps = Remainder < Size || Remainder > Stride - PointerSize;
      }
      if (Overlaps)
      {
        Visit(StoredPointer);
      }
    }
  }
};

} // namespace airec
