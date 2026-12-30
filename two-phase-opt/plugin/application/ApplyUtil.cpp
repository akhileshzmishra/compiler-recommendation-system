#include <llvm/Analysis/BlockFrequencyInfo.h>
#include <llvm/Analysis/TargetTransformInfo.h>
#include <llvm/Support/Format.h>
#include <llvm/Support/raw_ostream.h>
#include <two-phase-opt/plugin/application/ApplyUtil.h>
#include <two-phase-opt/plugin/common/PluginUtil.h>
using namespace llvm;

namespace airec {

void ApplyUtil::report(StringRef symbol, StringRef kind, const ApplyResult &result)
{
  const StringRef outcome = result.d_isApplied ? "applied " : "rejected ";
  PluginUtil::report("apply", outcome + symbol + ": " + kind + ", " + result.d_message);
}

void ApplyUtil::simplify(Function &function, PassBuilder &passBuilder, FunctionAnalysisManager &analyses)
{
  auto passes = passBuilder.buildFunctionSimplificationPipeline(OptimizationLevel::O2, ThinOrFullLTOPhase::None);
  analyses.invalidate(function, PreservedAnalyses::none());
  PreservedAnalyses preserved = passes.run(function, analyses);
  analyses.invalidate(function, preserved);
}

void ApplyUtil::erase(Function *function, FunctionAnalysisManager &analyses)
{
  analyses.clear(*function, function->getName());
  function->eraseFromParent();
}

double ApplyUtil::estimateCost(Function &function, FunctionAnalysisManager &analyses)
{
  const double extraDivisionCost = 20;
  analyses.invalidate(function, PreservedAnalyses::none());
  auto &frequencies = analyses.getResult<BlockFrequencyAnalysis>(function);
  auto &targetInfo = analyses.getResult<TargetIRAnalysis>(function);
  double total = 0;
  for (BasicBlock &block : function)
  {
    for (Instruction &inst : block)
    {
      auto llvmCost = targetInfo.getInstructionCost(&inst, TargetTransformInfo::TCK_SizeAndLatency);
      double cost = llvmCost.isValid() ? double(llvmCost.getValue().value()) : 1;
      // LLVM rates a division like a few additions; a real one is far slower.
      if (inst.isIntDivRem() && !isa<Constant>(inst.getOperand(1)))
      {
        cost += extraDivisionCost;
      }
      total += cost * frequencies.getBlockFreq(&block).getFrequency() / frequencies.getEntryFreq().getFrequency();
    }
  }
  return total;
}

std::string ApplyUtil::describeCosts(double before, double after)
{
  std::string text;
  raw_string_ostream(text) << format("%.1f to %.1f", before, after);
  return text;
}

} // namespace airec
