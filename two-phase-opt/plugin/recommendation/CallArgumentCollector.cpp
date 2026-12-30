#include <clang/AST/ExprCXX.h>
#include <string>
#include <two-phase-opt/plugin/recommendation/CallArgumentCollector.h>
using namespace clang;
namespace json = llvm::json;

namespace airec {

bool CallArgumentCollector::VisitCallExpr(CallExpr *call)
{
  const FunctionDecl *callee = call->getDirectCallee();
  if (!callee || call->isTypeDependent() || call->isValueDependent() || isa<CXXOperatorCallExpr>(call))
  {
    return true;
  }
  FunctionCalls &calls = d_callsByFunction[callee->getCanonicalDecl()];
  ++calls.d_callCount;
  for (unsigned index = 0; index < call->getNumArgs(); index++)
  {
    const Expr *argument = call->getArg(index);
    Expr::EvalResult evaluated;
    if (argument->getType()->isIntegralOrEnumerationType() && !argument->isValueDependent() &&
        argument->EvaluateAsInt(evaluated, d_context) && evaluated.Val.getInt().getSignificantBits() <= 64)
    {
      // Unsigned values from 2^63 on, such as std::string::npos, wrap to negative ones.
      const llvm::APSInt value = evaluated.Val.getInt().extOrTrunc(64);
      ++calls.d_constantArguments[index][value.getSExtValue()];
    }
  }
  return true;
}

void CallArgumentCollector::describeCalls(const FunctionDecl *function, json::Object &description) const
{
  auto found = d_callsByFunction.find(function);
  if (found == d_callsByFunction.end())
  {
    return;
  }
  json::Object constantArguments;
  for (auto &[index, counts] : found->second.d_constantArguments)
  {
    json::Object countOfValue;
    for (auto &[argument, count] : counts)
    {
      countOfValue[std::to_string(argument)] = count;
    }
    constantArguments[std::to_string(index)] = std::move(countOfValue);
  }
  description["calls_in_file"] = found->second.d_callCount;
  if (!constantArguments.empty())
  {
    description["constant_arguments"] = std::move(constantArguments);
  }
}

} // namespace airec
