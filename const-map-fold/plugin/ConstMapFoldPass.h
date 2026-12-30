// The LLVM pass: runs a Rewriter for every map the AST half recorded.
#pragma once
#include <llvm/IR/PassManager.h>

namespace cmf {

struct ConstMapFoldPass : llvm::PassInfoMixin<ConstMapFoldPass> {
  llvm::PreservedAnalyses run(llvm::Module &module, llvm::ModuleAnalysisManager &);

  static bool isRequired() { return true; }
};

} // namespace cmf
