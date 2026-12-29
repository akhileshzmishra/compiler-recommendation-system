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

std::vector<RecommendationPass::Recommendation> RecommendationPass::takeRecommendations(Module &Module)
{
  const char *const AnnotationsName = "llvm.global.annotations";
  std::vector<Recommendation> Recommendations;
  std::vector<Constant *> OtherAnnotations;
  auto *Annotations = Module.getGlobalVariable(AnnotationsName);
  if (!Annotations || !Annotations->hasInitializer())
  {
    return Recommendations;
  }
  for (Use &Entry : cast<ConstantArray>(Annotations->getInitializer())->operands())
  {
    auto *Annotation = cast<ConstantStruct>(Entry.get());
    auto *Target = dyn_cast<GlobalValue>(Annotation->getOperand(0)->stripPointerCasts());
    auto *TextGlobal = dyn_cast<GlobalVariable>(Annotation->getOperand(1)->stripPointerCasts());
    StringRef Text;
    if (TextGlobal && TextGlobal->hasInitializer())
    {
      if (auto *Data = dyn_cast<ConstantDataSequential>(TextGlobal->getInitializer()); Data && Data->isCString())
      {
        Text = Data->getAsCString();
      }
    }
    if (!Target || !Text.consume_front(PluginUtil::AnnotationPrefix))
    {
      OtherAnnotations.push_back(Annotation);
      continue;
    }
    auto Parsed = json::parse(Text);
    if (!Parsed)
    {
      consumeError(Parsed.takeError());
      continue;
    }
    if (auto *Details = Parsed->getAsObject())
    {
      Recommendations.push_back({Target, *Details});
    }
  }
  if (Recommendations.empty())
  {
    return Recommendations;
  }
  Annotations->eraseFromParent();
  if (!OtherAnnotations.empty())
  {
    auto *ArrayType = ArrayType::get(OtherAnnotations[0]->getType(), OtherAnnotations.size());
    auto *Remaining = new GlobalVariable(Module, ArrayType, false, GlobalValue::AppendingLinkage,
                                         ConstantArray::get(ArrayType, OtherAnnotations), AnnotationsName);
    Remaining->setSection("llvm.metadata");
  }
  return Recommendations;
}

std::optional<std::string> RecommendationPass::planFreeze(GlobalVariable *Object)
{
  if (!Object->hasLocalLinkage())
  {
    return "other files can see it";
  }
  if (Object->isThreadLocal())
  {
    return "each thread has its own copy";
  }
  if (Object->isConstant())
  {
    return "it is already constant data";
  }
  Function *Initializer = ObjectFreezer::findInitializer(Object);
  if (!Initializer)
  {
    return "it has no start-up code of its own";
  }
  Initializer->addFnAttr(Attribute::NoInline); // keep it in one piece until the check
  appendToCompilerUsed(*Object->getParent(), {Object});
  d_state->d_pendingFreezes.push_back({Object, Initializer});
  return std::nullopt;
}

PreservedAnalyses RecommendationPass::run(Module &Module, ModuleAnalysisManager &Analyses)
{
  std::vector<Recommendation> Recommendations = takeRecommendations(Module);
  if (PluginUtil::getEnvironment("AIREC_TRY_ALL"))
  {
    for (GlobalVariable &Global : Module.globals())
    {
      if (Global.hasLocalLinkage() && !Global.isConstant() && ObjectFreezer::findInitializer(&Global))
      {
        Recommendations.push_back({&Global, json::Object{{"kind", "freeze"}}});
      }
    }
  }
  if (Recommendations.empty())
  {
    return PreservedAnalyses::all();
  }
  auto &FunctionAnalyses = Analyses.getResult<FunctionAnalysisManagerModuleProxy>(Module).getManager();
  std::set<GlobalValue *> Seen;
  for (const Recommendation &Current : Recommendations)
  {
    const std::string Symbol = Current.d_target->getName().str();
    const std::string Kind = Current.d_details.getString("kind").value_or("").str();
    auto *TargetFunction = dyn_cast<Function>(Current.d_target);
    auto *TargetObject = dyn_cast<GlobalVariable>(Current.d_target);
    ApplyResult Result = ApplyResult::rejected("this kind of recommendation is not known here");
    if (!Seen.insert(Current.d_target).second)
    {
      Result = ApplyResult::rejected("only one recommendation per symbol is supported");
    }
    else if (TargetFunction && TargetFunction->isInterposable())
    {
      Result = ApplyResult::rejected("another file may replace this function");
    }
    else if (TargetFunction)
    {
      FunctionOptimizer Optimizer(TargetFunction, d_state->d_passBuilder, FunctionAnalyses);
      if (Kind == "table")
      {
        Result = Optimizer.applyTable(Current.d_details);
      }
      else if (Kind == "rewrite")
      {
        Result = Optimizer.applyRewrite(Current.d_details);
      }
      else if (Kind == "specialize")
      {
        Result = Optimizer.applySpecialize(Current.d_details);
      }
    }
    else if (TargetObject && Kind == "freeze")
    {
      auto Reason = planFreeze(TargetObject);
      if (!Reason)
      {
        continue; // FreezePass reports the result
      }
      Result = ApplyResult::rejected(*Reason);
    }
    ApplyUtil::report(Symbol, Kind, Result);
  }
  return PreservedAnalyses::none();
}

} // namespace airec
