// Every rule is an allow-list. Anything not recognised rejects the map.
#include <clang/AST/ASTContext.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/Basic/SourceManager.h>
#include <const-map-fold/plugin/AstUtil.h>
#include <const-map-fold/plugin/ImmutabilityChecker.h>
#include <cstdlib>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/StringSwitch.h>
#include <llvm/Support/raw_ostream.h>

using namespace clang;

namespace cmf {

bool ImmutabilityChecker::check(const VarDecl *variable)
{
  taint(variable, Track::Map);
  while (!d_workList.empty())
  {
    auto [declaration, track] = d_workList.back();
    d_workList.pop_back();
    auto references = d_collector.d_references.find(declaration);
    if (references == d_collector.d_references.end())
    {
      continue;
    }
    for (const DeclRefExpr *reference : references->second)
    {
      if (!usesOk(reference, track))
      {
        return false;
      }
    }
  }
  return true;
}

bool ImmutabilityChecker::taint(const ValueDecl *value, Track track)
{
  const Decl *declaration = value->getCanonicalDecl();
  auto [entry, isNew] = d_seen.try_emplace(declaration, track);
  if (isNew)
  {
    d_workList.push_back({declaration, track});
  }
  return isNew || entry->second == track;
}

bool ImmutabilityChecker::usesOk(const Expr *expression, Track track)
{
  auto parents = d_context.getParentMapContext().getParents(*expression);
  if (parents.empty())
  {
    return false;
  }
  for (const DynTypedNode &parent : parents)
  {
    bool isAllowed = false;
    if (auto *variable = parent.get<VarDecl>())
    {
      isAllowed = bindOk(variable, track);
    }
    else if (auto *binding = parent.get<BindingDecl>())
    {
      isAllowed = track == Track::Elem && taint(binding, track);
    }
    else if (auto *statement = parent.get<Stmt>())
    {
      isAllowed = parentOk(expression, statement, track);
    }
    if (!isAllowed)
    {
      if (d_failureLocation.isInvalid() || d_context.getSourceManager().isInSystemHeader(d_failureLocation))
      {
        d_failureLocation = expression->getExprLoc();
      }
      if (getenv("MAPFOLD_DEBUG"))
      {
        llvm::errs() << "rejected by parent:\n";
        parent.dump(llvm::errs(), d_context);
      }
      return false;
    }
  }
  return true;
}

bool ImmutabilityChecker::bindOk(const VarDecl *variable, Track track)
{
  if (variable->isExternallyVisible())
  {
    return false;
  }
  if (auto *decomposition = dyn_cast<DecompositionDecl>(variable))
  {
    for (const BindingDecl *binding : decomposition->bindings())
    {
      if (track != Track::Elem || !taint(binding, Track::Elem))
      {
        return false;
      }
      if (const VarDecl *holdingVariable = binding->getHoldingVar())
      {
        if (!taint(holdingVariable, Track::Elem))
        {
          return false;
        }
      }
    }
  }
  return taint(variable, track);
}

bool ImmutabilityChecker::parentOk(const Expr *expression, const Stmt *statement, Track track)
{
  if (isa<CompoundStmt, IfStmt, ForStmt, WhileStmt, DoStmt, LabelStmt, CXXForRangeStmt, SwitchCase, SwitchStmt,
          AttributedStmt>(statement))
  {
    return true; // value discarded or already converted
  }
  // Clang shares unchanged nodes between a template and its instantiations.
  // The template itself produces no code; the instantiation is the other
  // parent and is checked separately.
  if (auto *parent = dyn_cast<Expr>(statement);
      parent && (parent->isInstantiationDependent() || isa<UnresolvedMemberExpr>(parent)))
  {
    return true;
  }
  if (isa<ParenExpr, ExprWithCleanups, CXXBindTemporaryExpr, MaterializeTemporaryExpr, ConstantExpr>(statement))
  {
    return usesOk(cast<Expr>(statement), track);
  }
  if (auto *implicitCast = dyn_cast<ImplicitCastExpr>(statement))
  {
    switch (implicitCast->getCastKind())
    {
    case CK_LValueToRValue:
      // Reading a scalar copies it. A pointer to an element stays tracked.
      return track == Track::ElemPtr ? usesOk(implicitCast, track) : track == Track::Elem;
    case CK_NoOp:
    case CK_UserDefinedConversion:
    case CK_ConstructorConversion: return usesOk(implicitCast, track);
    default: return false;
    }
  }
  if (auto *explicitCast = dyn_cast<ExplicitCastExpr>(statement))
  {
    return explicitCast->getCastKind() == CK_ToVoid;
  }
  if (auto *conditional = dyn_cast<ConditionalOperator>(statement))
  {
    return usesOk(conditional, track);
  }
  if (auto *binary = dyn_cast<BinaryOperator>(statement))
  {
    return binary->getOpcode() == BO_Comma && (binary->getLHS() == expression || usesOk(binary, track));
  }
  if (auto *member = dyn_cast<MemberExpr>(statement))
  {
    return memberOk(member, track);
  }
  if (auto *lambda = dyn_cast<LambdaExpr>(statement))
  {
    // Plain captures: uses in the body name the captured variable itself.
    for (auto [capture, captureInit] : llvm::zip(lambda->captures(), lambda->capture_inits()))
    {
      if (captureInit && captureInit->IgnoreParenImpCasts() == expression->IgnoreParenImpCasts() &&
          (!capture.capturesVariable() || cast<VarDecl>(capture.getCapturedVar())->isInitCapture()))
      {
        return false;
      }
    }
    return isa<DeclRefExpr>(expression->IgnoreParenImpCasts());
  }
  if (auto *construct = dyn_cast<CXXConstructExpr>(statement))
  {
    return constructOk(expression, construct, track);
  }
  if (auto *call = dyn_cast<CallExpr>(statement))
  {
    return argumentOk(expression, call, track);
  }
  return false;
}

bool ImmutabilityChecker::memberOk(const MemberExpr *member, Track track)
{
  if (auto *field = dyn_cast<FieldDecl>(member->getMemberDecl()))
  {
    if (!AstUtil::isStdRecord(dyn_cast<CXXRecordDecl>(field->getParent()), "pair"))
    {
      return false;
    }
    if (member->isArrow())
    {
      return track == Track::ElemPtr && usesOk(member, Track::Elem);
    }
    return (track == Track::Elem || track == Track::Iter) && usesOk(member, track);
  }
  auto *method = dyn_cast<CXXMethodDecl>(member->getMemberDecl());
  if (!method || !method->getParent()->isInStdNamespace())
  {
    return false;
  }
  const CXXMemberCallExpr *call = nullptr;
  const Expr *current = member;
  while (!call)
  { // skip parentheses between the member and the call
    auto parents = d_context.getParentMapContext().getParents(*current);
    if (parents.size() != 1 || !parents[0].get<Expr>())
    {
      return false;
    }
    const Expr *parent = parents[0].get<Expr>();
    if (!(call = dyn_cast<CXXMemberCallExpr>(parent)) && !isa<ParenExpr>(parent))
    {
      return false;
    }
    current = parent;
  }
  StringRef name = AstUtil::nameOf(method);
  if (track == Track::Map)
  {
    if (name == "at")
    {
      return usesOk(call, Track::Elem);
    }
    return llvm::StringSwitch<bool>(name)
               .Cases("count", "contains", "size", "empty", "max_size", true)
               .Default(false) ||
           (llvm::StringSwitch<bool>(name)
                .Cases("find", "lower_bound", "upper_bound", "equal_range", true)
                .Cases("begin", "end", "cbegin", "cend", true)
                .Cases("rbegin", "rend", "crbegin", "crend", true)
                .Default(false) &&
            usesOk(call, Track::Iter));
  }
  if (track == Track::Iter)
  {
    if (name == "base")
    {
      return usesOk(call, track);
    }
    switch (method->getOverloadedOperator())
    {
    case OO_Star: return usesOk(call, Track::Elem);
    case OO_Arrow: return usesOk(call, Track::ElemPtr);
    default: return false;
    }
  }
  // Const member of a std::string element that returns a plain value.
  QualType resultType = call->getType();
  return track == Track::Elem && method->isConst() && AstUtil::isStdRecord(method->getParent(), "basic_string") &&
         call->isPRValue() && (resultType->isArithmeticType() || AstUtil::isStdRecord(resultType, "basic_string"));
}

bool ImmutabilityChecker::constructOk(const Expr *expression, const CXXConstructExpr *construct, Track track)
{
  const CXXConstructorDecl *constructor = construct->getConstructor();
  const CXXRecordDecl *record = constructor->getParent();
  if (record->isInStdNamespace())
  {
    if (track == Track::Iter && construct->getNumArgs() == 1 &&
        (AstUtil::nameOf(record) == "_Rb_tree_const_iterator" || AstUtil::nameOf(record) == "reverse_iterator" ||
         AstUtil::nameOf(record) == "pair"))
    {
      return usesOk(construct, track);
    }
    if (constructor->isCopyOrMoveConstructor())
    {
      if (track == Track::Map)
      {
        return AstUtil::nameOf(record) == "map";
      }
      if (track == Track::Elem) // copies of a value_type or std::string
      {
        return AstUtil::nameOf(record) == "basic_string" || AstUtil::nameOf(record) == "pair";
      }
    }
  }
  for (unsigned index = 0; index < construct->getNumArgs(); ++index)
  {
    if (construct->getArg(index) == expression)
    {
      return paramOk(constructor, index, track);
    }
  }
  return false;
}

bool ImmutabilityChecker::paramOk(const FunctionDecl *function, unsigned index, Track track)
{
  const FunctionDecl *definition = function->getDefinition();
  if (!definition || !d_collector.d_visitedFunctions.count(definition) || definition->hasAttr<WeakAttr>() ||
      index >= definition->getNumParams())
  {
    return false;
  }
  if (auto *method = dyn_cast<CXXMethodDecl>(definition); method && method->isVirtual())
  {
    return false;
  }
  return taint(definition->getParamDecl(index), track);
}

bool ImmutabilityChecker::argumentOk(const Expr *expression, const CallExpr *call, Track track)
{
  const FunctionDecl *function = call->getDirectCallee();
  if (!function)
  {
    return false;
  }
  unsigned index = 0;
  while (index < call->getNumArgs() && call->getArg(index) != expression)
  {
    ++index;
  }
  if (index == call->getNumArgs())
  {
    return false;
  }
  auto *method = dyn_cast<CXXMethodDecl>(function);
  bool isMemberOperator = isa<CXXOperatorCallExpr>(call) && method && !method->isStatic();

  if (AstUtil::isStdFunction(function))
  {
    OverloadedOperatorKind operatorKind = function->getOverloadedOperator();
    switch (operatorKind)
    {
    case OO_EqualEqual:
    case OO_ExclaimEqual:
    case OO_Less:
    case OO_Greater:
    case OO_LessEqual:
    case OO_GreaterEqual:
    case OO_Spaceship: return true;
    case OO_LessLess:
    case OO_Plus:
    case OO_PlusEqual:
      if (track == Track::Elem)
      {
        return true;
      }
      break;
    case OO_Star:
      if (track == Track::Iter)
      {
        return usesOk(call, Track::Elem);
      }
      break;
    case OO_Arrow:
      if (track == Track::Iter)
      {
        return usesOk(call, Track::ElemPtr);
      }
      break;
    case OO_PlusPlus:
    case OO_MinusMinus:
      if (track == Track::Iter)
      {
        return usesOk(call, track);
      }
      break;
    case OO_Equal:
      if (track == Track::Elem)
      {
        return index == 1 && AstUtil::isStdRecord(method->getParent(), "basic_string");
      }
      if (track == Track::Iter)
      {
        auto *assigned = dyn_cast<DeclRefExpr>(call->getArg(0)->IgnoreParenImpCasts());
        auto *variable = assigned ? dyn_cast<VarDecl>(assigned->getDecl()) : nullptr;
        return variable && !variable->isExternallyVisible() && taint(variable, track) &&
               (index == 0 || usesOk(call, track));
      }
      return false;
    default: break;
    }
    if (track == Track::Elem && AstUtil::nameOf(function) == "get" && index == 0) // pair member
    {
      return usesOk(call, track);
    }
    if (track == Track::Elem && method && !isMemberOperator &&
        llvm::StringSwitch<bool>(AstUtil::nameOf(function))
            .Cases("push_back", "push_front", "append", true)
            .Default(false))
    {
      return true; // these copy their argument
    }
  }
  if (isMemberOperator)
  {
    if (index == 0)
    {
      return false;
    }
    --index;
  }
  return paramOk(function, index, track);
}

} // namespace cmf
