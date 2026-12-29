#include <llvm/Transforms/Utils/Cloning.h>
#include <two-phase-opt/common/SafeExecute.h>
#include <two-phase-opt/plugin/proof/PointerTracker.h>
#include <two-phase-opt/plugin/proof/ProofUtil.h>
#include <two-phase-opt/plugin/proof/SymbolicExecutor.h>
using namespace llvm;

namespace airec {

std::optional<std::string> ProofUtil::whyMutable(GlobalVariable *Object, Function *Initializer,
                                                 const std::vector<MemoryBlock> &Memory, int RootBlock)
{
  PointerTracker Tracker(Object, Initializer, Memory);
  if (!Tracker.run(RootBlock))
  {
    return Tracker.failureReason();
  }
  // Another file may supply its own copy of an inline function, compiled
  // differently. Use a private copy of the code that was actually checked.
  for (Function *Original : Tracker.replaceableFunctions())
  {
    ValueToValueMapTy ValueMap;
    Function *PrivateCopy = CloneFunction(Original, ValueMap);
    PrivateCopy->setLinkage(GlobalValue::InternalLinkage);
    PrivateCopy->setComdat(nullptr);
    Original->replaceUsesWithIf(PrivateCopy, [](Use &FunctionUse) {
      auto *Call = dyn_cast<CallBase>(FunctionUse.getUser());
      return Call && Call->isCallee(&FunctionUse);
    });
  }
  return std::nullopt;
}

std::optional<std::string> ProofUtil::whyNotEquivalent(Function *Source, Function *Target)
{
  return safeExecute([&] { return findDifference(Source, Target); },
                     [](const std::exception &Error) { return std::string("solver error: ") + Error.what(); });
}

std::optional<std::string> ProofUtil::findDifference(Function *Source, Function *Target)
{
  z3::context Context;
  const unsigned SolverLimit = 60000000;
  std::vector<z3::expr> Arguments;
  for (Argument &Arg : Source->args())
  {
    if (!Arg.getType()->isIntegerTy() || Arg.getType()->getIntegerBitWidth() > 64)
    {
      return "it takes something other than plain integers";
    }
    if (!Arg.hasAttribute(Attribute::NoUndef))
    {
      return "an argument may be uninitialised";
    }
    Arguments.push_back(
        Context.bv_const(("a" + std::to_string(Arg.getArgNo())).c_str(), Arg.getType()->getIntegerBitWidth()));
  }
  if (!Source->getReturnType()->isIntegerTy())
  {
    return "it returns something other than a plain integer";
  }
  SymbolicExecutor SourceExecutor(Context, Arguments, SolverLimit);
  SymbolicExecutor TargetExecutor(Context, Arguments, SolverLimit);
  if (!SourceExecutor.run(Source))
  {
    return "original: " + SourceExecutor.failureReason();
  }
  if (!TargetExecutor.run(Target))
  {
    return "replacement: " + TargetExecutor.failureReason();
  }
  // Look for an input where the original is well defined and the replacement
  // is undefined, poison or different.
  unsigned Width = Source->getReturnType()->getIntegerBitWidth();
  const z3::expr False = Context.bool_val(false);
  auto mergeOutcomes = [&](const SymbolicExecutor &Executor, z3::expr &IsDefined, z3::expr &Result) {
    z3::expr IsBad = False;
    for (const PathOutcome &Outcome : Executor.outcomes())
    {
      const auto &Returned = Outcome.d_returnValue;
      if (Returned)
      {
        IsDefined = IsDefined || (Outcome.d_condition && !Outcome.d_isUndefined && !Returned->d_isPoison);
        Result = z3::ite(Outcome.d_condition, Returned->d_value, Result);
      }
      IsBad = IsBad || (Outcome.d_condition &&
                        (Returned ? Outcome.d_isUndefined || Returned->d_isPoison : Outcome.d_isUndefined));
    }
    IsDefined = IsDefined && !IsBad;
  };
  z3::expr SourceDefined = False, TargetDefined = False;
  z3::expr SourceResult = Context.bv_val(0, Width), TargetResult = SourceResult;
  mergeOutcomes(SourceExecutor, SourceDefined, SourceResult);
  mergeOutcomes(TargetExecutor, TargetDefined, TargetResult);
  z3::solver Solver(Context, "QF_BV");
  Solver.set("rlimit", SolverLimit);
  Solver.add(SourceDefined && !(TargetDefined && SourceResult == TargetResult));
  z3::check_result Different = Solver.check();
  if (Different == z3::unsat)
  {
    return std::nullopt;
  }
  if (Different == z3::unknown)
  {
    return "the solver could not decide within its limit";
  }
  std::string Message = "wrong for input";
  z3::model Counterexample = Solver.get_model();
  for (auto &Arg : Arguments)
  {
    Message += " " + Counterexample.eval(Arg, true).get_decimal_string(0);
  }
  return Message + ": the original returns " + Counterexample.eval(SourceResult, true).get_decimal_string(0) +
         ", the replacement " +
         (Counterexample.eval(TargetDefined, true).is_true()
              ? Counterexample.eval(TargetResult, true).get_decimal_string(0)
              : "is undefined");
}

} // namespace airec
