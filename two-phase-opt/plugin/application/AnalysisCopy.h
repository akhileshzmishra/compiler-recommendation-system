// A private, simplified copy of a function with visible callees inlined. It is
// for analysis only, and is deleted together with this object.
#pragma once
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>

namespace airec {

class AnalysisCopy {
public:
  AnalysisCopy(llvm::Function *original, llvm::PassBuilder &passBuilder, llvm::FunctionAnalysisManager &analyses);
  ~AnalysisCopy();
  AnalysisCopy(const AnalysisCopy &) = delete;
  AnalysisCopy &operator=(const AnalysisCopy &) = delete;

  llvm::Function *function() const { return d_function; }

private:
  llvm::Function *d_function = nullptr;
  llvm::FunctionAnalysisManager &d_analyses;

  void inlineCalls(const llvm::Function *original);
};

} // namespace airec
