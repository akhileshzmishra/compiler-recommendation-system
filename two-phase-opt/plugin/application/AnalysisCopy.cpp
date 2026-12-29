#include <llvm/IR/InstrTypes.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <two-phase-opt/plugin/application/AnalysisCopy.h>
#include <two-phase-opt/plugin/application/ApplyUtil.h>
#include <vector>
using namespace llvm;

namespace airec {

AnalysisCopy::AnalysisCopy(Function *Original, PassBuilder &PassBuilder, FunctionAnalysisManager &Analyses)
    : d_analyses(Analyses)
{
  ValueToValueMapTy ValueMap;
  d_function = CloneFunction(Original, ValueMap);
  d_function->setLinkage(GlobalValue::InternalLinkage);
  d_function->setComdat(nullptr);
  d_function->setName("airec.scratch");
  inlineCalls(Original);
  ApplyUtil::simplify(*d_function, PassBuilder, d_analyses);
}

AnalysisCopy::~AnalysisCopy() { ApplyUtil::erase(d_function, d_analyses); }

void AnalysisCopy::inlineCalls(const Function *Original)
{
  const int MaxRounds = 8;
  const size_t MaxCallsPerRound = 200;
  for (int Round = 0; Round < MaxRounds; Round++)
  {
    std::vector<CallBase *> Calls;
    for (BasicBlock &Block : *d_function)
    {
      for (Instruction &Inst : Block)
      {
        if (auto *Call = dyn_cast<CallBase>(&Inst))
        {
          if (Function *Callee = Call->getCalledFunction(); Callee && !Callee->isDeclaration() &&
                                                            !Callee->isInterposable() && Callee != Original &&
                                                            Callee != d_function)
          {
            Calls.push_back(Call);
          }
        }
      }
    }
    if (Calls.empty() || Calls.size() > MaxCallsPerRound)
    {
      break;
    }
    for (CallBase *Call : Calls)
    {
      InlineFunctionInfo InlineInfo;
      InlineFunction(*Call, InlineInfo);
    }
  }
}

} // namespace airec
