// The apply phase: the two passes that check recommendations and change the IR.
#pragma once
#include <llvm/IR/PassManager.h>
#include <llvm/IR/ValueHandle.h>
#include <llvm/Passes/PassBuilder.h>
#include <memory>
#include <vector>

namespace airec {

struct Freeze {
  llvm::WeakTrackingVH GV, Init;
};

struct State {
  llvm::PassBuilder &PB;
  std::vector<Freeze> Freezes;
  State(llvm::PassBuilder &PB) : PB(PB) {}
};

struct Early : llvm::PassInfoMixin<Early> {
  std::shared_ptr<State> S;
  Early(std::shared_ptr<State> S) : S(S) {}
  static bool isRequired() { return true; }
  llvm::PreservedAnalyses run(llvm::Module &M, llvm::ModuleAnalysisManager &MAM);
};

struct Middle : llvm::PassInfoMixin<Middle> { // after inlining, before vectorising
  std::shared_ptr<State> S;
  Middle(std::shared_ptr<State> S) : S(S) {}
  static bool isRequired() { return true; }
  llvm::PreservedAnalyses run(llvm::Module &M, llvm::ModuleAnalysisManager &MAM);
};

} // namespace airec
