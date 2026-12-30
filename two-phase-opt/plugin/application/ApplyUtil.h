// Small helpers for the apply phase.
#pragma once
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <string>
#include <two-phase-opt/plugin/application/ApplyResult.h>

namespace airec {

class ApplyUtil {
public:
  ApplyUtil() = delete;

  // Prints the result if AIREC_REPORT is set.
  static void report(llvm::StringRef symbol, llvm::StringRef kind, const ApplyResult &result);

  // Runs LLVM's usual O2 simplification on one function.
  static void simplify(llvm::Function &function, llvm::PassBuilder &passBuilder,
                       llvm::FunctionAnalysisManager &analyses);

  static void erase(llvm::Function *function, llvm::FunctionAnalysisManager &analyses);

  // LLVM's cost of each instruction, weighted by how often it should run.
  static double estimateCost(llvm::Function &function, llvm::FunctionAnalysisManager &analyses);

  // "4.0 to 2.0"
  static std::string describeCosts(double before, double after);
};

} // namespace airec
