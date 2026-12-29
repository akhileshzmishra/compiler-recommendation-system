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
  FunctionOptimizer(llvm::Function *Function, llvm::PassBuilder &PassBuilder, llvm::FunctionAnalysisManager &Analyses)
      : d_function(Function), d_passBuilder(PassBuilder), d_analyses(Analyses)
  {
  }

  ApplyResult applyTable(const llvm::json::Object &Recommendation);
  ApplyResult applyRewrite(const llvm::json::Object &Recommendation);
  ApplyResult applySpecialize(const llvm::json::Object &Recommendation);

private:
  llvm::Function *d_function = nullptr;
  llvm::PassBuilder &d_passBuilder;
  llvm::FunctionAnalysisManager &d_analyses;

  // Runs the function for Count inputs from First on. Returns a reason on failure.
  std::optional<std::string> computeAnswers(int64_t First, uint64_t Count, llvm::Type *ElementType,
                                            std::vector<llvm::Constant *> &Answers);

  // Moves the existing code to a block called "general" and returns it. The
  // entry block keeps the local variables and is left without a terminator.
  llvm::BasicBlock *splitOffGeneralCode();

  // The cost of a copy of the function, with a parameter fixed to Known if it is given.
  double estimateCostWith(unsigned ParameterIndex, llvm::ConstantInt *Known);

  // Replaces the function's code with that of Replacement, and deletes Replacement.
  void takeBodyFrom(llvm::Function *Replacement);
};

} // namespace airec
