// Turns an object that is built at start-up into constant data: runs the
// start-up code now, and proves that the object never changes afterwards.
#pragma once
#include <cstdint>
#include <llvm/IR/Module.h>
#include <optional>
#include <set>
#include <string>
#include <two-phase-opt/plugin/application/ApplyResult.h>
#include <two-phase-opt/plugin/interpreter/MemoryBlock.h>
#include <vector>

namespace airec {

class ObjectFreezer {
public:
  ObjectFreezer(llvm::GlobalVariable *Object, llvm::Function *Initializer)
      : d_object(Object), d_initializer(Initializer), d_module(*Object->getParent())
  {
  }

  // The function that builds this object at start-up, or null.
  static llvm::Function *findInitializer(llvm::GlobalVariable *Object);

  // On success, the object and its initializer are gone.
  ApplyResult run();

  // The functions that used the object. They can now be simplified further.
  const std::set<llvm::Function *> &changedFunctions() const { return d_changedFunctions; }

private:
  llvm::GlobalVariable *d_object = nullptr;
  llvm::Function *d_initializer = nullptr;
  llvm::Module &d_module;
  std::vector<MemoryBlock> d_memory{}; // when the start-up code has finished
  int d_rootBlock = 0;                 // the object itself
  std::set<int> d_reachableBlocks{};
  uint64_t d_reachableBytes = 0;
  std::vector<llvm::GlobalVariable *> d_newGlobals{}; // by block; null if the block gets none
  std::vector<llvm::StructType *> d_newTypes{};
  std::set<llvm::Function *> d_changedFunctions{};

  // These return a reason on failure.
  std::optional<std::string> evaluateInitializer();
  std::optional<std::string> collectReachableBlocks();
  std::optional<std::string> fillNewGlobals();

  void declareNewGlobals();
  llvm::Constant *makeInitialValue(int BlockIndex, const std::vector<llvm::GlobalVariable *> &GlobalOfBlock) const;
  void collectChangedFunctions();
  void removeInitializer();
};

} // namespace airec
