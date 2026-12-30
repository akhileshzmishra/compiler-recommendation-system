#include <llvm/Transforms/Utils/Cloning.h>
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/plugin/proof/PointerTracker.h>
#include <two-phase-opt/plugin/proof/ProofUtil.h>
#include <two-phase-opt/plugin/proof/SymbolicExecutor.h>
using namespace llvm;

namespace airec {

std::optional<std::string> ProofUtil::whyMutable(GlobalVariable *object, Function *initializer,
                                                 const std::vector<MemoryBlock> &memory, int rootBlock)
{
  PointerTracker tracker(object, initializer, memory);
  if (!tracker.run(rootBlock))
  {
    return tracker.failureReason();
  }
  // Another file may supply its own copy of an inline function, compiled
  // differently. Use a private copy of the code that was actually checked.
  for (Function *original : tracker.replaceableFunctions())
  {
    ValueToValueMapTy valueMap;
    Function *privateCopy = CloneFunction(original, valueMap);
    privateCopy->setLinkage(GlobalValue::InternalLinkage);
    privateCopy->setComdat(nullptr);
    original->replaceUsesWithIf(privateCopy, [](Use &functionUse) {
      auto *call = dyn_cast<CallBase>(functionUse.getUser());
      return call && call->isCallee(&functionUse);
    });
  }
  return std::nullopt;
}

std::optional<std::string> ProofUtil::whyNotEquivalent(Function *source, Function *target)
{
  return safeExecute([&] { return findDifference(source, target); },
                     [](const std::exception &error) { return std::string("solver error: ") + error.what(); });
}

std::optional<std::string> ProofUtil::findDifference(Function *source, Function *target)
{
  z3::context context;
  const unsigned solverLimit = 60000000;
  std::vector<z3::expr> arguments;
  for (Argument &arg : source->args())
  {
    if (!arg.getType()->isIntegerTy() || arg.getType()->getIntegerBitWidth() > 64)
    {
      return "it takes something other than plain integers";
    }
    if (!arg.hasAttribute(Attribute::NoUndef))
    {
      return "an argument may be uninitialised";
    }
    arguments.push_back(
        context.bv_const(("a" + std::to_string(arg.getArgNo())).c_str(), arg.getType()->getIntegerBitWidth()));
  }
  if (!source->getReturnType()->isIntegerTy())
  {
    return "it returns something other than a plain integer";
  }
  SymbolicExecutor sourceExecutor(context, arguments, solverLimit);
  SymbolicExecutor targetExecutor(context, arguments, solverLimit);
  if (!sourceExecutor.run(source))
  {
    return "original: " + sourceExecutor.failureReason();
  }
  if (!targetExecutor.run(target))
  {
    return "replacement: " + targetExecutor.failureReason();
  }
  // Look for an input where the original is well defined and the replacement
  // is undefined, poison or different.
  unsigned width = source->getReturnType()->getIntegerBitWidth();
  const z3::expr falseExpr = context.bool_val(false);
  auto mergeOutcomes = [&](const SymbolicExecutor &executor, z3::expr &isDefined, z3::expr &result) {
    z3::expr isBad = falseExpr;
    for (const PathOutcome &outcome : executor.outcomes())
    {
      const auto &returned = outcome.d_returnValue;
      if (returned)
      {
        isDefined = isDefined || (outcome.d_condition && !outcome.d_isUndefined && !returned->d_isPoison);
        result = z3::ite(outcome.d_condition, returned->d_value, result);
      }
      isBad = isBad || (outcome.d_condition &&
                        (returned ? outcome.d_isUndefined || returned->d_isPoison : outcome.d_isUndefined));
    }
    isDefined = isDefined && !isBad;
  };
  z3::expr sourceDefined = falseExpr, targetDefined = falseExpr;
  z3::expr sourceResult = context.bv_val(0, width), targetResult = sourceResult;
  mergeOutcomes(sourceExecutor, sourceDefined, sourceResult);
  mergeOutcomes(targetExecutor, targetDefined, targetResult);
  z3::solver solver(context, "QF_BV");
  solver.set("rlimit", solverLimit);
  solver.add(sourceDefined && !(targetDefined && sourceResult == targetResult));
  z3::check_result different = solver.check();
  if (different == z3::unsat)
  {
    return std::nullopt;
  }
  if (different == z3::unknown)
  {
    return "the solver could not decide within its limit";
  }
  std::string message = "wrong for input";
  z3::model counterexample = solver.get_model();
  for (auto &arg : arguments)
  {
    message += " " + counterexample.eval(arg, true).get_decimal_string(0);
  }
  return message + ": the original returns " + counterexample.eval(sourceResult, true).get_decimal_string(0) +
         ", the replacement " +
         (counterexample.eval(targetDefined, true).is_true()
              ? counterexample.eval(targetResult, true).get_decimal_string(0)
              : "is undefined");
}

} // namespace airec
