#include <clang/AST/ExprCXX.h>
#include <string>
#include <two-phase-opt/plugin/recommendation/CallArgumentCollector.h>
using namespace clang;
namespace json = llvm::json;

namespace airec {

bool CallArgumentCollector::VisitCallExpr(CallExpr *Call)
{
  const FunctionDecl *Callee = Call->getDirectCallee();
  if (!Callee || Call->isTypeDependent() || Call->isValueDependent() || isa<CXXOperatorCallExpr>(Call))
  {
    return true;
  }
  FunctionCalls &Calls = d_callsByFunction[Callee->getCanonicalDecl()];
  ++Calls.d_callCount;
  for (unsigned Index = 0; Index < Call->getNumArgs(); Index++)
  {
    const Expr *Argument = Call->getArg(Index);
    Expr::EvalResult Evaluated;
    if (Argument->getType()->isIntegralOrEnumerationType() && !Argument->isValueDependent() &&
        Argument->EvaluateAsInt(Evaluated, d_context) && Evaluated.Val.getInt().getSignificantBits() <= 64)
    {
      // Unsigned values from 2^63 on, such as std::string::npos, wrap to negative ones.
      const llvm::APSInt Value = Evaluated.Val.getInt().extOrTrunc(64);
      ++Calls.d_constantArguments[Index][Value.getSExtValue()];
    }
  }
  return true;
}

void CallArgumentCollector::describeCalls(const FunctionDecl *Function, json::Object &Description) const
{
  auto Found = d_callsByFunction.find(Function);
  if (Found == d_callsByFunction.end())
  {
    return;
  }
  json::Object ConstantArguments;
  for (auto &[Index, Counts] : Found->second.d_constantArguments)
  {
    json::Object CountOfValue;
    for (auto &[Argument, Count] : Counts)
    {
      CountOfValue[std::to_string(Argument)] = Count;
    }
    ConstantArguments[std::to_string(Index)] = std::move(CountOfValue);
  }
  Description["calls_in_file"] = Found->second.d_callCount;
  if (!ConstantArguments.empty())
  {
    Description["constant_arguments"] = std::move(ConstantArguments);
  }
}

} // namespace airec
