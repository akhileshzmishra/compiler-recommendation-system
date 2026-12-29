#include <llvm/IR/InstrTypes.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <two-phase-opt/plugin/application/AnalysisCopy.h>
#include <two-phase-opt/plugin/application/ApplyUtil.h>
#include <vector>
using namespace llvm;

namespace airec {

AnalysisCopy::AnalysisCopy(Function *original, PassBuilder &passBuilder, FunctionAnalysisManager &analyses)
    : d_analyses(analyses)
{
  ValueToValueMapTy valueMap;
  d_function = CloneFunction(original, valueMap);
  d_function->setLinkage(GlobalValue::InternalLinkage);
  d_function->setComdat(nullptr);
  d_function->setName("airec.scratch");
  inlineCalls(original);
  ApplyUtil::simplify(*d_function, passBuilder, d_analyses);
}

AnalysisCopy::~AnalysisCopy() { ApplyUtil::erase(d_function, d_analyses); }

void AnalysisCopy::inlineCalls(const Function *original)
{
  const int maxRounds = 8;
  const size_t maxCallsPerRound = 200;
  for (int round = 0; round < maxRounds; round++)
  {
    std::vector<CallBase *> calls;
    for (BasicBlock &block : *d_function)
    {
      for (Instruction &inst : block)
      {
        if (auto *call = dyn_cast<CallBase>(&inst))
        {
          if (Function *callee = call->getCalledFunction(); callee && !callee->isDeclaration() &&
                                                            !callee->isInterposable() && callee != original &&
                                                            callee != d_function)
          {
            calls.push_back(call);
          }
        }
      }
    }
    if (calls.empty() || calls.size() > maxCallsPerRound)
    {
      break;
    }
    for (CallBase *call : calls)
    {
      InlineFunctionInfo inlineInfo;
      InlineFunction(*call, inlineInfo);
    }
  }
}

} // namespace airec
