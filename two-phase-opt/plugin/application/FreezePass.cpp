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

PreservedAnalyses FreezePass::run(Module &module, ModuleAnalysisManager &analyses)
{
  const std::vector<PendingFreeze> pendingFreezes = std::exchange(d_state->d_pendingFreezes, {});
  if (pendingFreezes.empty())
  {
    return PreservedAnalyses::all();
  }
  removeFromUsedLists(module, [&](Constant *used) {
    return any_of(pendingFreezes, [&](const PendingFreeze &pending) { return (Value *)pending.d_object == used; });
  });
  std::set<Function *> changedFunctions;
  for (const PendingFreeze &pending : pendingFreezes)
  {
    auto *object = dyn_cast_or_null<GlobalVariable>(pending.d_object);
    auto *initializer = dyn_cast_or_null<Function>(pending.d_initializer);
    if (!object || !initializer)
    {
      continue;
    }
    const std::string symbol = object->getName().str();
    ObjectFreezer freezer(object, initializer);
    const ApplyResult result =
        initializer->hasOneUse() ? freezer.run() : ApplyResult::rejected("its start-up code is used twice");
    if (result.d_isApplied)
    {
      changedFunctions.insert(freezer.changedFunctions().begin(), freezer.changedFunctions().end());
    }
    else
    {
      initializer->removeFnAttr(Attribute::NoInline);
    }
    ApplyUtil::report(symbol, "freeze", result);
  }
  analyses.invalidate(module, PreservedAnalyses::none());
  auto &functionAnalyses = analyses.getResult<FunctionAnalysisManagerModuleProxy>(module).getManager();
  for (Function &function : module)
  {
    if (changedFunctions.count(&function) && !function.isDeclaration())
    {
      ApplyUtil::simplify(function, d_state->d_passBuilder, functionAnalyses);
    }
  }
  ModulePassManager cleanup;
  cleanup.addPass(GlobalOptPass());
  cleanup.addPass(GlobalDCEPass());
  cleanup.run(module, analyses);
  return PreservedAnalyses::none();
}

} // namespace airec
