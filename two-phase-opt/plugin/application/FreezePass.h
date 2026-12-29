// The second pass of the apply phase. Freezes the objects that
// RecommendationPass noted. Runs after inlining and before vectorising.
#pragma once
#include <llvm/IR/PassManager.h>
#include <memory>
#include <two-phase-opt/plugin/application/ApplyState.h>
#include <utility>

namespace airec {

class FreezePass : public llvm::PassInfoMixin<FreezePass> {
public:
  explicit FreezePass(std::shared_ptr<ApplyState> state) : d_state(std::move(state)) {}

  static bool isRequired() { return true; }

  llvm::PreservedAnalyses run(llvm::Module &module, llvm::ModuleAnalysisManager &analyses);

private:
  std::shared_ptr<ApplyState> d_state{};
};

} // namespace airec
