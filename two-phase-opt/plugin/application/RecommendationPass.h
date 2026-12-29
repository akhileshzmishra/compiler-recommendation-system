// The first pass of the apply phase. Reads the recommendations that the
// recommend phase attached and applies those for functions. Objects to freeze
// are only noted here; FreezePass handles them after inlining.
#pragma once
#include <llvm/IR/PassManager.h>
#include <llvm/Support/JSON.h>
#include <memory>
#include <optional>
#include <string>
#include <two-phase-opt/plugin/application/ApplyState.h>
#include <utility>
#include <vector>

namespace airec {

class RecommendationPass : public llvm::PassInfoMixin<RecommendationPass> {
public:
  explicit RecommendationPass(std::shared_ptr<ApplyState> State) : d_state(std::move(State)) {}

  static bool isRequired() { return true; }

  llvm::PreservedAnalyses run(llvm::Module &Module, llvm::ModuleAnalysisManager &Analyses);

private:
  struct Recommendation {
    llvm::GlobalValue *d_target = nullptr;
    llvm::json::Object d_details{};
  };

  std::shared_ptr<ApplyState> d_state{};

  // Reads the recommendations, and removes their annotations from the module.
  static std::vector<Recommendation> takeRecommendations(llvm::Module &Module);

  // Returns a reason if the object cannot be frozen.
  std::optional<std::string> planFreeze(llvm::GlobalVariable *Object);
};

} // namespace airec
