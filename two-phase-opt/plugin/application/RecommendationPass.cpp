#include <llvm/IR/Constants.h>
#include <llvm/IR/Module.h>
#include <llvm/Transforms/Utils/ModuleUtils.h>
#include <set>
#include <two-phase-opt/plugin/application/ApplyUtil.h>
#include <two-phase-opt/plugin/application/FunctionOptimizer.h>
#include <two-phase-opt/plugin/application/ObjectFreezer.h>
#include <two-phase-opt/plugin/application/RecommendationPass.h>
#include <two-phase-opt/plugin/common/PluginUtil.h>
using namespace llvm;

namespace airec {

std::vector<RecommendationPass::Recommendation> RecommendationPass::takeRecommendations(Module &module)
{
  const char *const annotationsName = "llvm.global.annotations";
  std::vector<Recommendation> recommendations;
  std::vector<Constant *> otherAnnotations;
  auto *annotations = module.getGlobalVariable(annotationsName);
  if (!annotations || !annotations->hasInitializer())
  {
    return recommendations;
  }
  for (Use &entry : cast<ConstantArray>(annotations->getInitializer())->operands())
  {
    auto *annotation = cast<ConstantStruct>(entry.get());
    auto *target = dyn_cast<GlobalValue>(annotation->getOperand(0)->stripPointerCasts());
    auto *textGlobal = dyn_cast<GlobalVariable>(annotation->getOperand(1)->stripPointerCasts());
    StringRef text;
    if (textGlobal && textGlobal->hasInitializer())
    {
      if (auto *data = dyn_cast<ConstantDataSequential>(textGlobal->getInitializer()); data && data->isCString())
      {
        text = data->getAsCString();
      }
    }
    if (!target || !text.consume_front(PluginUtil::d_annotationPrefix))
    {
      otherAnnotations.push_back(annotation);
      continue;
    }
    auto parsed = json::parse(text);
    if (!parsed)
    {
      consumeError(parsed.takeError());
      continue;
    }
    if (auto *details = parsed->getAsObject())
    {
      recommendations.push_back({target, *details});
    }
  }
  if (recommendations.empty())
  {
    return recommendations;
  }
  annotations->eraseFromParent();
  if (!otherAnnotations.empty())
  {
    auto *arrayType = ArrayType::get(otherAnnotations[0]->getType(), otherAnnotations.size());
    auto *remaining = new GlobalVariable(module, arrayType, false, GlobalValue::AppendingLinkage,
                                         ConstantArray::get(arrayType, otherAnnotations), annotationsName);
    remaining->setSection("llvm.metadata");
  }
  return recommendations;
}

std::optional<std::string> RecommendationPass::planFreeze(GlobalVariable *object)
{
  if (!object->hasLocalLinkage())
  {
    return "other files can see it";
  }
  if (object->isThreadLocal())
  {
    return "each thread has its own copy";
  }
  if (object->isConstant())
  {
    return "it is already constant data";
  }
  Function *initializer = ObjectFreezer::findInitializer(object);
  if (!initializer)
  {
    return "it has no start-up code of its own";
  }
  initializer->addFnAttr(Attribute::NoInline); // keep it in one piece until the check
  appendToCompilerUsed(*object->getParent(), {object});
  d_state->d_pendingFreezes.push_back({object, initializer});
  return std::nullopt;
}

PreservedAnalyses RecommendationPass::run(Module &module, ModuleAnalysisManager &analyses)
{
  std::vector<Recommendation> recommendations = takeRecommendations(module);
  if (PluginUtil::getEnvironment("AIREC_TRY_ALL"))
  {
    for (GlobalVariable &global : module.globals())
    {
      if (global.hasLocalLinkage() && !global.isConstant() && ObjectFreezer::findInitializer(&global))
      {
        recommendations.push_back({&global, json::Object{{"kind", "freeze"}}});
      }
    }
  }
  if (recommendations.empty())
  {
    return PreservedAnalyses::all();
  }
  auto &functionAnalyses = analyses.getResult<FunctionAnalysisManagerModuleProxy>(module).getManager();
  std::set<GlobalValue *> seen;
  for (const Recommendation &current : recommendations)
  {
    const std::string symbol = current.d_target->getName().str();
    const std::string kind = current.d_details.getString("kind").value_or("").str();
    auto *targetFunction = dyn_cast<Function>(current.d_target);
    auto *targetObject = dyn_cast<GlobalVariable>(current.d_target);
    ApplyResult result = ApplyResult::rejected("this kind of recommendation is not known here");
    if (!seen.insert(current.d_target).second)
    {
      result = ApplyResult::rejected("only one recommendation per symbol is supported");
    }
    else if (targetFunction && targetFunction->isInterposable())
    {
      result = ApplyResult::rejected("another file may replace this function");
    }
    else if (targetFunction)
    {
      FunctionOptimizer optimizer(targetFunction, d_state->d_passBuilder, functionAnalyses);
      if (kind == "table")
      {
        result = optimizer.applyTable(current.d_details);
      }
      else if (kind == "rewrite")
      {
        result = optimizer.applyRewrite(current.d_details);
      }
      else if (kind == "specialize")
      {
        result = optimizer.applySpecialize(current.d_details);
      }
    }
    else if (targetObject && kind == "freeze")
    {
      auto reason = planFreeze(targetObject);
      if (!reason)
      {
        continue; // FreezePass reports the result
      }
      result = ApplyResult::rejected(*reason);
    }
    ApplyUtil::report(symbol, kind, result);
  }
  return PreservedAnalyses::none();
}

} // namespace airec
