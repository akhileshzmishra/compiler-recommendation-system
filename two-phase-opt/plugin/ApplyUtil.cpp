#include <llvm/Analysis/BlockFrequencyInfo.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/Support/Format.h>
#include <llvm/Support/Process.h>
#include <llvm/Support/raw_ostream.h>
#include <two-phase-opt/plugin/ApplyUtil.h>
using namespace llvm;

namespace airec {

std::optional<std::string> ApplyUtil::getEnvironment(const char *Name) { return sys::Process::GetEnv(Name); }

void ApplyUtil::report(StringRef Symbol, StringRef Kind, const ApplyResult &Result) {
  static const bool IsEnabled = getEnvironment("AIREC_REPORT").has_value();
  if (IsEnabled)
    errs() << "apply: " << (Result.d_isApplied ? "applied" : "rejected") << " " << Symbol << ": " << Kind << ", "
           << Result.d_message << "\n";
}

void ApplyUtil::simplify(Function &Function, PassBuilder &PassBuilder, FunctionAnalysisManager &Analyses) {
  auto Passes = PassBuilder.buildFunctionSimplificationPipeline(OptimizationLevel::O2, ThinOrFullLTOPhase::None);
  Analyses.invalidate(Function, PreservedAnalyses::none());
  PreservedAnalyses Preserved = Passes.run(Function, Analyses);
  Analyses.invalidate(Function, Preserved);
}

void ApplyUtil::erase(Function *Function, FunctionAnalysisManager &Analyses) {
  Analyses.clear(*Function, Function->getName());
  Function->eraseFromParent();
}

double ApplyUtil::estimateCost(Function &Function, FunctionAnalysisManager &Analyses) {
  const double ExtraDivisionCost = 20;
  Analyses.invalidate(Function, PreservedAnalyses::none());
  auto &Frequencies = Analyses.getResult<BlockFrequencyAnalysis>(Function);
  auto &TargetInfo = Analyses.getResult<TargetIRAnalysis>(Function);
  double Total = 0;
  for (BasicBlock &Block : Function)
    for (Instruction &Inst : Block) {
      auto LlvmCost = TargetInfo.getInstructionCost(&Inst, TargetTransformInfo::TCK_SizeAndLatency);
      double Cost = LlvmCost.isValid() ? double(LlvmCost.getValue().value()) : 1;
      // LLVM rates a division like a few additions; a real one is far slower.
      if (Inst.isIntDivRem() && !isa<Constant>(Inst.getOperand(1))) Cost += ExtraDivisionCost;
      Total += Cost * Frequencies.getBlockFreq(&Block).getFrequency() / Frequencies.getEntryFreq().getFrequency();
    }
  return Total;
}

std::string ApplyUtil::describeCosts(double Before, double After) {
  std::string Text;
  raw_string_ostream(Text) << format("%.1f to %.1f", Before, After);
  return Text;
}

} // namespace airec
