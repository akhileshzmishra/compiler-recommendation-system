// Applies a recommendation to one function, if its own safety argument goes through:
//   table       run the function for every input in the range, keep the answers
//   rewrite     take new IR from the model, prove it equal with Z3
//   specialize  add a guarded fast path; the original stays behind the guard
#pragma once
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/JSON.h>
#include <optional>
#include <string>
#include <two-phase-opt/plugin/application/ApplyResult.h>
#include <vector>

namespace airec {

class FunctionOptimizer {
public:
  FunctionOptimizer(llvm::Function *function, llvm::PassBuilder &passBuilder, llvm::FunctionAnalysisManager &analyses)
      : d_function(function), d_passBuilder(passBuilder), d_analyses(analyses)
  {
  }

  ApplyResult applyTable(const llvm::json::Object &recommendation);
  ApplyResult applyRewrite(const llvm::json::Object &recommendation);
  ApplyResult applySpecialize(const llvm::json::Object &recommendation);

private:
  llvm::Function *d_function = nullptr;
  llvm::PassBuilder &d_passBuilder;
  llvm::FunctionAnalysisManager &d_analyses;

  // Runs the function for count inputs from first on. Returns a reason on failure.
  std::optional<std::string> computeAnswers(int64_t first, uint64_t count, llvm::Type *elementType,
                                            std::vector<llvm::Constant *> &answers);

  // Moves the existing code to a block called "general" and returns it. The
  // entry block keeps the local variables and is left without a terminator.
  llvm::BasicBlock *splitOffGeneralCode();

  // The cost of a copy of the function, with a parameter fixed to known if it is given.
  double estimateCostWith(unsigned parameterIndex, llvm::ConstantInt *known);

  // Replaces the function's code with that of replacement, and deletes replacement.
  void takeBodyFrom(llvm::Function *replacement);
};

} // namespace airec
