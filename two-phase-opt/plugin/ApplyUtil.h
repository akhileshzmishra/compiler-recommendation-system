// Small helpers for the apply phase.
#pragma once
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <optional>
#include <string>
#include <two-phase-opt/plugin/ApplyResult.h>

namespace airec {

class ApplyUtil {
public:
  ApplyUtil() = delete;

  static std::optional<std::string> getEnvironment(const char *Name);

  // Prints the result if AIREC_REPORT is set.
  static void report(llvm::StringRef Symbol, llvm::StringRef Kind, const ApplyResult &Result);

  // Runs LLVM's usual O2 simplification on one function.
  static void simplify(llvm::Function &Function, llvm::PassBuilder &PassBuilder,
                       llvm::FunctionAnalysisManager &Analyses);

  static void erase(llvm::Function *Function, llvm::FunctionAnalysisManager &Analyses);

  // LLVM's cost of each instruction, weighted by how often it should run.
  static double estimateCost(llvm::Function &Function, llvm::FunctionAnalysisManager &Analyses);

  // "4.0 to 2.0"
  static std::string describeCosts(double Before, double After);
};

} // namespace airec
