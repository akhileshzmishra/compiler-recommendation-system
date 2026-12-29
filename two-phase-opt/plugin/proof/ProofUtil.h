// The proofs that the Apply phase needs before it changes code.
#pragma once
#include <llvm/IR/Function.h>
#include <llvm/IR/GlobalVariable.h>
#include <optional>
#include <string>
#include <two-phase-opt/plugin/interpreter/MemoryBlock.h>
#include <vector>

namespace airec {

// Each function returns nothing if the proof succeeds, and otherwise the reason it failed.
class ProofUtil {
public:
  ProofUtil() = delete;

  // Proves that nothing outside Initializer can write to, free or leak Object,
  // which is in block RootBlock, or any memory reachable from it. On success,
  // calls to inline functions the proof relies on go to private copies.
  static std::optional<std::string> whyMutable(llvm::GlobalVariable *Object, llvm::Function *Initializer,
                                               const std::vector<MemoryBlock> &Memory, int RootBlock);

  // Proves with Z3 that Target may replace Source for every input. "Undecided" is a failure.
  static std::optional<std::string> whyNotEquivalent(llvm::Function *Source, llvm::Function *Target);

private:
  // The proof behind whyNotEquivalent. Throws z3::exception if the solver fails.
  static std::optional<std::string> findDifference(llvm::Function *Source, llvm::Function *Target);
};

} // namespace airec
