#include <llvm/IR/Module.h>
#include <llvm/Transforms/IPO/GlobalDCE.h>
#include <llvm/Transforms/IPO/GlobalOpt.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>
#include <set>
#include <two-phase-opt/plugin/application/ApplyUtil.h>
#include <two-phase-opt/plugin/application/FreezePass.h>
#include <two-phase-opt/plugin/application/ObjectFreezer.h>
using namespace llvm;

namespace airec {

PreservedAnalyses FreezePass::run(Module &Module, ModuleAnalysisManager &Analyses)
{
  const std::vector<PendingFreeze> PendingFreezes = std::exchange(d_state->d_pendingFreezes, {});
  if (PendingFreezes.empty())
  {
    return PreservedAnalyses::all();
  }
  removeFromUsedLists(Module, [&](Constant *Used) {
    return any_of(PendingFreezes, [&](const PendingFreeze &Pending) { return (Value *)Pending.d_object == Used; });
  });
  std::set<Function *> ChangedFunctions;
  for (const PendingFreeze &Pending : PendingFreezes)
  {
    auto *Object = dyn_cast_or_null<GlobalVariable>(Pending.d_object);
    auto *Initializer = dyn_cast_or_null<Function>(Pending.d_initializer);
    if (!Object || !Initializer)
    {
      continue;
    }
    const std::string Symbol = Object->getName().str();
    ObjectFreezer Freezer(Object, Initializer);
    const ApplyResult Result =
        Initializer->hasOneUse() ? Freezer.run() : ApplyResult::rejected("its start-up code is used twice");
    if (Result.d_isApplied)
    {
      ChangedFunctions.insert(Freezer.changedFunctions().begin(), Freezer.changedFunctions().end());
    }
    else
    {
      Initializer->removeFnAttr(Attribute::NoInline);
    }
    ApplyUtil::report(Symbol, "freeze", Result);
  }
  Analyses.invalidate(Module, PreservedAnalyses::none());
  auto &FunctionAnalyses = Analyses.getResult<FunctionAnalysisManagerModuleProxy>(Module).getManager();
  for (Function &Function : Module)
  {
    if (ChangedFunctions.count(&Function) && !Function.isDeclaration())
    {
      ApplyUtil::simplify(Function, d_state->d_passBuilder, FunctionAnalyses);
    }
  }
  ModulePassManager Cleanup;
  Cleanup.addPass(GlobalOptPass());
  Cleanup.addPass(GlobalDCEPass());
  Cleanup.run(Module, Analyses);
  return PreservedAnalyses::none();
}

} // namespace airec
