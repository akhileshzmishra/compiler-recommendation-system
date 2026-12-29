// AST half: find const std::map variables, prove that the initialiser is
// constant and that no code can modify the elements, and record the contents.
// Every rule is an allow-list. Anything not recognised rejects the map.
#include <algorithm>
#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/Mangle.h>
#include <clang/AST/ParentMapContext.h>
#include <clang/AST/RecordLayout.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <const-map-fold/plugin/Action.h>
#include <const-map-fold/plugin/Consumer.h>
#include <const-map-fold/plugin/ImmutabilityChecker.h>
#include <const-map-fold/plugin/InitReader.h>
#include <const-map-fold/plugin/MapInfo.h>
#include <llvm/ADT/DenseSet.h>
#include <llvm/ADT/StringSwitch.h>
#include <optional>

using namespace clang;

std::vector<cmf::MapInfo> cmf::folds;
bool cmf::report = false;

namespace {

StringRef nameOf(const NamedDecl *d) { return d && d->getIdentifier() ? d->getName() : StringRef(); }

bool isStdRecord(const CXXRecordDecl *r, StringRef name) { return r && r->isInStdNamespace() && nameOf(r) == name; }

bool isStdRecord(QualType t, StringRef name)
{
  return isStdRecord(t.getNonReferenceType()->getAsCXXRecordDecl(), name);
}

bool isStdString(QualType t, const ASTContext &c)
{
  auto *s = dyn_cast_or_null<ClassTemplateSpecializationDecl>(t.getNonReferenceType()->getAsCXXRecordDecl());
  return isStdRecord(s, "basic_string") && s->getTemplateArgs()[0].getAsType()->isCharType() &&
         isStdRecord(s->getTemplateArgs()[1].getAsType(), "char_traits") &&
         isStdRecord(s->getTemplateArgs()[2].getAsType(), "allocator") &&
         c.getTypeSize(c.getTypeDeclType(s)) == 256; // new-ABI libstdc++ layout
}

// Decl::isInStdNamespace looks only at the direct parent, so ask the class.
bool isStdFunction(const FunctionDecl *f)
{
  auto *m = dyn_cast<CXXMethodDecl>(f);
  return m ? m->getParent()->isInStdNamespace() : f->isInStdNamespace();
}

} // namespace

namespace cmf {

// ---------------------------------------------------------------- collection

bool Collector::TraverseDecl(Decl *d)
{
  if (d)
  {
    if (auto *dc = dyn_cast<DeclContext>(d))
    {
      if ((isa<FunctionDecl>(d) || isa<CXXRecordDecl>(d)) && dc->isDependentContext())
      {
        return true;
      }
    }
  }
  return RecursiveASTVisitor::TraverseDecl(d);
}

bool Collector::VisitVarDecl(VarDecl *v)
{
  if (v->isThisDeclarationADefinition() == VarDecl::Definition && v->hasGlobalStorage() &&
      !v->getType()->isDependentType() && isStdRecord(v->getType(), "map") && !v->getType()->isReferenceType())
  {
    d_maps.push_back(v);
  }
  return true;
}

bool Collector::VisitDeclRefExpr(DeclRefExpr *e)
{
  d_refs[e->getDecl()->getCanonicalDecl()].push_back(e);
  return true;
}

bool Collector::VisitFunctionDecl(FunctionDecl *f)
{
  if (f->doesThisDeclarationHaveABody())
  {
    d_visited.insert(f);
  }
  return true;
}

// -------------------------------------------------------------- escape check

bool ImmutabilityChecker::check(const VarDecl *v)
{
  taint(v, Track::Map);
  while (!d_work.empty())
  {
    auto [d, k] = d_work.back();
    d_work.pop_back();
    auto it = d_col.d_refs.find(d);
    if (it == d_col.d_refs.end())
    {
      continue;
    }
    for (const DeclRefExpr *e : it->second)
    {
      if (!usesOk(e, k))
      {
        return false;
      }
    }
  }
  return true;
}

bool ImmutabilityChecker::taint(const ValueDecl *v, Track k)
{
  const Decl *d = v->getCanonicalDecl();
  auto [it, isNew] = d_seen.try_emplace(d, k);
  if (isNew)
  {
    d_work.push_back({d, k});
  }
  return isNew || it->second == k;
}

bool ImmutabilityChecker::usesOk(const Expr *e, Track k)
{
  auto parents = d_ctx.getParentMapContext().getParents(*e);
  if (parents.empty())
  {
    return false;
  }
  for (const DynTypedNode &p : parents)
  {
    bool ok = false;
    if (auto *v = p.get<VarDecl>())
    {
      ok = bindOk(v, k);
    }
    else if (auto *b = p.get<BindingDecl>())
    {
      ok = k == Track::Elem && taint(b, k);
    }
    else if (auto *s = p.get<Stmt>())
    {
      ok = parentOk(e, s, k);
    }
    if (!ok)
    {
      if (d_where.isInvalid() || d_ctx.getSourceManager().isInSystemHeader(d_where))
      {
        d_where = e->getExprLoc();
      }
      if (getenv("MAPFOLD_DEBUG"))
      {
        llvm::errs() << "rejected by parent:\n";
        p.dump(llvm::errs(), d_ctx);
      }
      return false;
    }
  }
  return true;
}

bool ImmutabilityChecker::bindOk(const VarDecl *v, Track k)
{
  if (v->isExternallyVisible())
  {
    return false;
  }
  if (auto *dd = dyn_cast<DecompositionDecl>(v))
  {
    for (const BindingDecl *b : dd->bindings())
    {
      if (k != Track::Elem || !taint(b, Track::Elem))
      {
        return false;
      }
      if (const VarDecl *h = b->getHoldingVar())
      {
        if (!taint(h, Track::Elem))
        {
          return false;
        }
      }
    }
  }
  return taint(v, k);
}

bool ImmutabilityChecker::parentOk(const Expr *e, const Stmt *s, Track k)
{
  if (isa<CompoundStmt, IfStmt, ForStmt, WhileStmt, DoStmt, LabelStmt, CXXForRangeStmt, SwitchCase, SwitchStmt,
          AttributedStmt>(s))
  {
    return true; // value discarded or already converted
  }
  // Clang shares unchanged nodes between a template and its instantiations.
  // The template itself produces no code; the instantiation is the other
  // parent and is checked separately.
  if (auto *x = dyn_cast<Expr>(s); x && (x->isInstantiationDependent() || isa<UnresolvedMemberExpr>(x)))
  {
    return true;
  }
  if (isa<ParenExpr, ExprWithCleanups, CXXBindTemporaryExpr, MaterializeTemporaryExpr, ConstantExpr>(s))
  {
    return usesOk(cast<Expr>(s), k);
  }
  if (auto *c = dyn_cast<ImplicitCastExpr>(s))
  {
    switch (c->getCastKind())
    {
    case CK_LValueToRValue:
      // Reading a scalar copies it. A pointer to an element stays tracked.
      return k == Track::ElemPtr ? usesOk(c, k) : k == Track::Elem;
    case CK_NoOp:
    case CK_UserDefinedConversion:
    case CK_ConstructorConversion: return usesOk(c, k);
    default: return false;
    }
  }
  if (auto *c = dyn_cast<ExplicitCastExpr>(s))
  {
    return c->getCastKind() == CK_ToVoid;
  }
  if (auto *c = dyn_cast<ConditionalOperator>(s))
  {
    return usesOk(c, k);
  }
  if (auto *b = dyn_cast<BinaryOperator>(s))
  {
    return b->getOpcode() == BO_Comma && (b->getLHS() == e || usesOk(b, k));
  }
  if (auto *m = dyn_cast<MemberExpr>(s))
  {
    return memberOk(m, k);
  }
  if (auto *l = dyn_cast<LambdaExpr>(s))
  {
    // Plain captures: uses in the body name the captured variable itself.
    for (auto [cap, init] : llvm::zip(l->captures(), l->capture_inits()))
    {
      if (init && init->IgnoreParenImpCasts() == e->IgnoreParenImpCasts() &&
          (!cap.capturesVariable() || cast<VarDecl>(cap.getCapturedVar())->isInitCapture()))
      {
        return false;
      }
    }
    return isa<DeclRefExpr>(e->IgnoreParenImpCasts());
  }
  if (auto *c = dyn_cast<CXXConstructExpr>(s))
  {
    return constructOk(e, c, k);
  }
  if (auto *c = dyn_cast<CallExpr>(s))
  {
    return argumentOk(e, c, k);
  }
  return false;
}

bool ImmutabilityChecker::memberOk(const MemberExpr *m, Track k)
{
  if (auto *f = dyn_cast<FieldDecl>(m->getMemberDecl()))
  {
    if (!isStdRecord(dyn_cast<CXXRecordDecl>(f->getParent()), "pair"))
    {
      return false;
    }
    if (m->isArrow())
    {
      return k == Track::ElemPtr && usesOk(m, Track::Elem);
    }
    return (k == Track::Elem || k == Track::Iter) && usesOk(m, k);
  }
  auto *method = dyn_cast<CXXMethodDecl>(m->getMemberDecl());
  if (!method || !method->getParent()->isInStdNamespace())
  {
    return false;
  }
  const CXXMemberCallExpr *call = nullptr;
  const Expr *cur = m;
  while (!call)
  { // skip parentheses between the member and the call
    auto ps = d_ctx.getParentMapContext().getParents(*cur);
    if (ps.size() != 1 || !ps[0].get<Expr>())
    {
      return false;
    }
    const Expr *p = ps[0].get<Expr>();
    if (!(call = dyn_cast<CXXMemberCallExpr>(p)) && !isa<ParenExpr>(p))
    {
      return false;
    }
    cur = p;
  }
  StringRef n = nameOf(method);
  if (k == Track::Map)
  {
    if (n == "at")
    {
      return usesOk(call, Track::Elem);
    }
    return llvm::StringSwitch<bool>(n).Cases("count", "contains", "size", "empty", "max_size", true).Default(false) ||
           (llvm::StringSwitch<bool>(n)
                .Cases("find", "lower_bound", "upper_bound", "equal_range", true)
                .Cases("begin", "end", "cbegin", "cend", true)
                .Cases("rbegin", "rend", "crbegin", "crend", true)
                .Default(false) &&
            usesOk(call, Track::Iter));
  }
  if (k == Track::Iter)
  {
    if (n == "base")
    {
      return usesOk(call, k);
    }
    switch (method->getOverloadedOperator())
    {
    case OO_Star: return usesOk(call, Track::Elem);
    case OO_Arrow: return usesOk(call, Track::ElemPtr);
    default: return false;
    }
  }
  // Const member of a std::string element that returns a plain value.
  QualType r = call->getType();
  return k == Track::Elem && method->isConst() && isStdRecord(method->getParent(), "basic_string") &&
         call->isPRValue() && (r->isArithmeticType() || isStdRecord(r, "basic_string"));
}

bool ImmutabilityChecker::constructOk(const Expr *e, const CXXConstructExpr *c, Track k)
{
  const CXXConstructorDecl *d = c->getConstructor();
  const CXXRecordDecl *r = d->getParent();
  if (r->isInStdNamespace())
  {
    if (k == Track::Iter && c->getNumArgs() == 1 &&
        (nameOf(r) == "_Rb_tree_const_iterator" || nameOf(r) == "reverse_iterator" || nameOf(r) == "pair"))
    {
      return usesOk(c, k);
    }
    if (d->isCopyOrMoveConstructor())
    {
      if (k == Track::Map)
      {
        return nameOf(r) == "map";
      }
      if (k == Track::Elem) // copies of a value_type or std::string
      {
        return nameOf(r) == "basic_string" || nameOf(r) == "pair";
      }
    }
  }
  for (unsigned i = 0; i < c->getNumArgs(); ++i)
  {
    if (c->getArg(i) == e)
    {
      return paramOk(d, i, k);
    }
  }
  return false;
}

bool ImmutabilityChecker::paramOk(const FunctionDecl *f, unsigned i, Track k)
{
  const FunctionDecl *def = f->getDefinition();
  if (!def || !d_col.d_visited.count(def) || def->hasAttr<WeakAttr>() || i >= def->getNumParams())
  {
    return false;
  }
  if (auto *m = dyn_cast<CXXMethodDecl>(def); m && m->isVirtual())
  {
    return false;
  }
  return taint(def->getParamDecl(i), k);
}

bool ImmutabilityChecker::argumentOk(const Expr *e, const CallExpr *c, Track k)
{
  const FunctionDecl *f = c->getDirectCallee();
  if (!f)
  {
    return false;
  }
  unsigned idx = 0;
  while (idx < c->getNumArgs() && c->getArg(idx) != e)
  {
    ++idx;
  }
  if (idx == c->getNumArgs())
  {
    return false;
  }
  auto *method = dyn_cast<CXXMethodDecl>(f);
  bool isMemberOp = isa<CXXOperatorCallExpr>(c) && method && !method->isStatic();

  if (isStdFunction(f))
  {
    OverloadedOperatorKind o = f->getOverloadedOperator();
    switch (o)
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
      if (k == Track::Elem)
      {
        return true;
      }
      break;
    case OO_Star:
      if (k == Track::Iter)
      {
        return usesOk(c, Track::Elem);
      }
      break;
    case OO_Arrow:
      if (k == Track::Iter)
      {
        return usesOk(c, Track::ElemPtr);
      }
      break;
    case OO_PlusPlus:
    case OO_MinusMinus:
      if (k == Track::Iter)
      {
        return usesOk(c, k);
      }
      break;
    case OO_Equal:
      if (k == Track::Elem)
      {
        return idx == 1 && isStdRecord(method->getParent(), "basic_string");
      }
      if (k == Track::Iter)
      {
        auto *l = dyn_cast<DeclRefExpr>(c->getArg(0)->IgnoreParenImpCasts());
        auto *v = l ? dyn_cast<VarDecl>(l->getDecl()) : nullptr;
        return v && !v->isExternallyVisible() && taint(v, k) && (idx == 0 || usesOk(c, k));
      }
      return false;
    default: break;
    }
    if (k == Track::Elem && nameOf(f) == "get" && idx == 0) // pair member
    {
      return usesOk(c, k);
    }
    if (k == Track::Elem && method && !isMemberOp &&
        llvm::StringSwitch<bool>(nameOf(f)).Cases("push_back", "push_front", "append", true).Default(false))
    {
      return true; // these copy their argument
    }
  }
  if (isMemberOp)
  {
    if (idx == 0)
    {
      return false;
    }
    --idx;
  }
  return paramOk(f, idx, k);
}

// -------------------------------------------------------------- initialiser

const Expr *InitReader::strip(const Expr *e)
{
  while (true)
  {
    const Expr *n = e->IgnoreParens();
    if (auto *x = dyn_cast<FullExpr>(n))
    {
      n = x->getSubExpr();
    }
    else if (auto *x = dyn_cast<MaterializeTemporaryExpr>(n))
    {
      n = x->getSubExpr();
    }
    else if (auto *x = dyn_cast<CXXBindTemporaryExpr>(n))
    {
      n = x->getSubExpr();
    }
    else if (auto *x = dyn_cast<CastExpr>(n);
             x && (x->getCastKind() == CK_NoOp || x->getCastKind() == CK_ConstructorConversion))
    {
      n = x->getSubExpr();
    }
    if (n == e)
    {
      return e;
    }
    e = n;
  }
}

bool InitReader::supported(QualType t, bool key)
{
  t = t.getCanonicalType().getUnqualifiedType();
  if (t->isIntegralOrEnumerationType())
  {
    return !t->isBitIntType() && d_ctx.getTypeSize(t) <= 64;
  }
  if (isStdString(t, d_ctx))
  {
    return true;
  }
  if (key)
  {
    return false;
  }
  return t->isSpecificBuiltinType(BuiltinType::Float) || t->isSpecificBuiltinType(BuiltinType::Double) || isCharPtr(t);
}

bool InitReader::isCharPtr(QualType t)
{
  return t->isPointerType() && t->getPointeeType()->isCharType() && t->getPointeeType().isConstQualified();
}

std::optional<Component> InitReader::fromAPValue(const APValue &v, QualType to)
{
  Component c;
  if (to->isIntegralOrEnumerationType() && v.isInt())
  {
    c.d_bits = d_ctx.getTypeSize(to);
    c.d_int = to->isBooleanType() ? v.getInt() != 0 : v.getInt().extOrTrunc(c.d_bits).getZExtValue();
    return c;
  }
  if (to->isRealFloatingType())
  {
    const llvm::fltSemantics &sem = d_ctx.getFloatTypeSemantics(to);
    llvm::APFloat f(sem);
    bool lost;
    if (v.isFloat())
    {
      f = v.getFloat();
      f.convert(sem, llvm::APFloat::rmNearestTiesToEven, &lost);
    }
    else if (v.isInt())
    {
      f.convertFromAPInt(v.getInt(), v.getInt().isSigned(), llvm::APFloat::rmNearestTiesToEven);
    }
    else
    {
      return std::nullopt;
    }
    c.d_k = d_ctx.getTypeSize(to) == 32 ? Kind::Float : Kind::Double;
    c.d_int = f.bitcastToAPInt().getZExtValue();
    return c;
  }
  if (isCharPtr(to) && v.isLValue())
  {
    if (v.isNullPointer())
    {
      c.d_k = Kind::NullPtr;
      return c;
    }
    auto *base = v.getLValueBase().dyn_cast<const Expr *>();
    auto *sl = dyn_cast_or_null<StringLiteral>(base);
    if (!sl || sl->getCharByteWidth() != 1 || !v.getLValueOffset().isZero())
    {
      return std::nullopt;
    }
    c.d_k = Kind::CStr;
    c.d_str = sl->getBytes().str();
    return c;
  }
  return std::nullopt;
}

std::optional<APValue> InitReader::evaluate(const Expr *e)
{
  Expr::EvalResult r;
  if (e->isValueDependent() || !e->EvaluateAsRValue(r, d_ctx) || r.HasSideEffects || r.HasUndefinedBehavior)
  {
    return std::nullopt;
  }
  return r.Val;
}

std::optional<Component> InitReader::read(const Expr *e, QualType to)
{
  to = to.getCanonicalType().getUnqualifiedType();
  e = strip(e);
  if (!isStdString(to, d_ctx))
  {
    if (auto *sl = dyn_cast<StringLiteral>(e))
    {
      if (!isCharPtr(to) || sl->getCharByteWidth() != 1)
      {
        return std::nullopt;
      }
      Component c;
      c.d_k = Kind::CStr;
      c.d_str = sl->getBytes().str();
      return c;
    }
    auto v = evaluate(e);
    return v ? fromAPValue(*v, to) : std::nullopt;
  }
  // std::string: from a const char* constant, or nested copies of one.
  Component c;
  c.d_k = Kind::StdString;
  if (auto *ce = dyn_cast<CXXConstructExpr>(e))
  {
    if (!isStdString(ce->getType(), d_ctx))
    {
      return std::nullopt;
    }
    if (ce->getNumArgs() == 0)
    {
      return c;
    }
    for (unsigned i = 1; i < ce->getNumArgs(); ++i)
    {
      if (!isa<CXXDefaultArgExpr>(ce->getArg(i)))
      {
        return std::nullopt;
      }
    }
    if (!ce->getConstructor()->isCopyOrMoveConstructor() &&
        !isCharPtr(ce->getConstructor()->getParamDecl(0)->getType()))
    {
      return std::nullopt;
    }
    return read(ce->getArg(0), to);
  }
  if (auto *x = dyn_cast<ImplicitCastExpr>(e); x && x->getCastKind() == CK_ArrayToPointerDecay)
  {
    return read(x->getSubExpr(), to);
  }
  std::optional<Component> p;
  if (isa<StringLiteral>(e) || isCharPtr(e->getType()))
  {
    p = read(e, d_ctx.getPointerType(d_ctx.CharTy.withConst()));
  }
  if (!p || p->d_k != Kind::CStr)
  {
    return std::nullopt;
  }
  c.d_str = p->d_str.substr(0, p->d_str.find('\0')); // strlen semantics
  return c;
}

std::optional<std::pair<Component, Component>> InitReader::readPair(const Expr *e, QualType kt, QualType vt)
{
  e = strip(e);
  if (!isStdString(kt, d_ctx) && !isStdString(vt, d_ctx))
  {
    auto v = evaluate(e);
    if (!v || !v->isStruct() || v->getStructNumFields() != 2)
    {
      return std::nullopt;
    }
    auto a = fromAPValue(v->getStructField(0), kt);
    auto b = fromAPValue(v->getStructField(1), vt);
    if (!a || !b)
    {
      return std::nullopt;
    }
    return std::make_pair(*a, *b);
  }
  auto *ce = dyn_cast<CXXConstructExpr>(e);
  if (!ce || !isStdRecord(ce->getType(), "pair"))
  {
    return std::nullopt;
  }
  if (ce->getNumArgs() == 1 && ce->getConstructor()->isCopyOrMoveConstructor())
  {
    return readPair(ce->getArg(0), kt, vt);
  }
  if (ce->getNumArgs() != 2)
  {
    return std::nullopt;
  }
  auto a = read(ce->getArg(0), kt);
  auto b = read(ce->getArg(1), vt);
  if (!a || !b)
  {
    return std::nullopt;
  }
  return std::make_pair(*a, *b);
}

bool InitReader::readMap(const Expr *e, QualType kt, QualType vt, cmf::MapInfo &info)
{
  if (!e)
  {
    return false;
  }
  e = strip(e);
  auto *ce = dyn_cast<CXXConstructExpr>(e);
  if (!ce || !isStdRecord(ce->getType(), "map"))
  {
    return false;
  }
  if (ce->getNumArgs() == 1 && ce->getConstructor()->isCopyOrMoveConstructor())
  {
    return readMap(ce->getArg(0), kt, vt, info);
  }
  if (ce->getNumArgs() == 0)
  {
    return true;
  }
  for (unsigned i = 1; i < ce->getNumArgs(); ++i)
  {
    if (!isa<CXXDefaultArgExpr>(ce->getArg(i)))
    {
      return false;
    }
  }
  auto *il = dyn_cast<CXXStdInitializerListExpr>(strip(ce->getArg(0)));
  if (!il)
  {
    return false;
  }
  auto *list = dyn_cast<InitListExpr>(strip(il->getSubExpr()));
  if (!list || list->hasArrayFiller())
  {
    return false;
  }
  for (const Expr *elem : list->inits())
  {
    auto p = readPair(elem, kt, vt);
    if (!p)
    {
      return false;
    }
    info.d_elems.push_back(*p);
  }
  // std::map order, first duplicate wins.
  bool isSigned = kt->isSignedIntegerOrEnumerationType();
  auto less = [&](const auto &a, const auto &b) {
    if (a.first.d_k == Kind::StdString)
    {
      return a.first.d_str < b.first.d_str;
    }
    if (!isSigned)
    {
      return a.first.d_int < b.first.d_int;
    }
    return llvm::SignExtend64(a.first.d_int, a.first.d_bits) < llvm::SignExtend64(b.first.d_int, b.first.d_bits);
  };
  std::stable_sort(info.d_elems.begin(), info.d_elems.end(), less);
  info.d_elems.erase(std::unique(info.d_elems.begin(), info.d_elems.end(),
                                 [&](const auto &a, const auto &b) { return !less(a, b) && !less(b, a); }),
                     info.d_elems.end());
  return true;
}

// ----------------------------------------------------------------- consumer

void Consumer::HandleTranslationUnit(ASTContext &ctx)
{
  cmf::folds.clear();
  if (d_ci.getDiagnostics().hasErrorOccurred())
  {
    return;
  }
  const TargetInfo &t = ctx.getTargetInfo();
  if (t.getPointerWidth(LangAS::Default) != 64 || t.isBigEndian())
  {
    return;
  }
  Collector col;
  col.TraverseDecl(ctx.getTranslationUnitDecl());
  for (VarDecl *v : col.d_maps)
  {
    cmf::MapInfo info;
    SourceLocation loc = v->getLocation();
    std::string why = examine(ctx, col, v, info, loc);
    if (why.empty())
    {
      cmf::folds.push_back(std::move(info));
    }
    else
    {
      remark(loc, "'" + v->getNameAsString() + "' left alone: " + why);
    }
  }
}

void Consumer::remark(SourceLocation l, const std::string &msg)
{
  if (!cmf::report)
  {
    return;
  }
  auto &d = d_ci.getDiagnostics();
  d.Report(l, d.getCustomDiagID(DiagnosticsEngine::Remark, "const-map-fold: %0")) << msg;
}

std::string Consumer::examine(ASTContext &ctx, Collector &col, VarDecl *v, cmf::MapInfo &info, SourceLocation &loc)
{
  QualType mt = v->getType().getCanonicalType();
  if (!mt.isConstQualified() || mt.isVolatileQualified())
  {
    return "not const";
  }
  if (v->getTLSKind() != VarDecl::TLS_None)
  {
    return "thread_local";
  }
  if (v->isInline() || v->isTemplated() || v->getTemplateSpecializationKind() != TSK_Undeclared)
  {
    return "inline or template variable, shared with other files";
  }
  for (const Attr *a : v->attrs())
  {
    if (!isa<UnusedAttr, UsedAttr>(a))
    {
      return "has an attribute that may affect placement or order";
    }
  }
  if (!d_trust && v->isExternallyVisible())
  {
    return "visible to other files, which could change an element";
  }

  auto *map = cast<ClassTemplateSpecializationDecl>(mt->getAsCXXRecordDecl());
  const TemplateArgumentList &args = map->getTemplateArgs();
  QualType kt = args[0].getAsType().getCanonicalType();
  QualType vt = args[1].getAsType().getCanonicalType();
  InitReader reader(ctx);
  if (vt.hasQualifiers() || !reader.supported(kt, true) || !reader.supported(vt, false))
  {
    return "key or value type is not supported yet";
  }
  if (!comparatorOk(args[2].getAsType(), kt))
  {
    return "comparator is not the built-in std::less<Key>";
  }
  if (!isStdRecord(args[3].getAsType(), "allocator"))
  {
    return "custom allocator";
  }
  if (!layout(ctx, map, kt, vt, info))
  {
    return "standard library layout is not the libstdc++ one";
  }
  if (!reader.readMap(v->getInit(), kt, vt, info))
  {
    return "initialiser is not a constant list";
  }
  if (!d_trust)
  {
    ImmutabilityChecker c(ctx, col);
    if (!c.check(v))
    {
      loc = c.d_where;
      return "cannot prove this use never changes an element";
    }
  }
  ASTNameGenerator names(ctx);
  info.d_name = names.getName(v);
  info.d_staticLocal = v->isStaticLocal();
  for (const CXXMethodDecl *m : map->methods())
  {
    if (!m->isConst() || m->getNumParams() != 1)
    {
      continue;
    }
    auto o = llvm::StringSwitch<int>(nameOf(m))
                 .Case("at", int(cmf::Op::At))
                 .Case("find", int(cmf::Op::Find))
                 .Case("count", int(cmf::Op::Count))
                 .Case("contains", int(cmf::Op::Contains))
                 .Default(-1);
    if (o >= 0)
    {
      info.d_methods[names.getName(m)] = cmf::Op(o);
    }
  }
  return "";
}

bool Consumer::comparatorOk(QualType cmp, QualType kt)
{
  auto *r = dyn_cast_or_null<ClassTemplateSpecializationDecl>(cmp->getAsCXXRecordDecl());
  if (!isStdRecord(r, "less") || r->getSpecializationKind() != TSK_ImplicitInstantiation ||
      r->getTemplateArgs()[0].getAsType().getCanonicalType() != kt.getUnqualifiedType())
  {
    return false;
  }
  if (!kt->isEnumeralType())
  {
    return true;
  }
  for (const CXXMethodDecl *m : r->methods()) // an enum may overload '<'
  {
    if (m->getOverloadedOperator() == OO_Call && m->getDefinition())
    {
      if (auto *b = dyn_cast_or_null<CompoundStmt>(m->getDefinition()->getBody()); b && b->size() == 1)
      {
        if (auto *ret = dyn_cast<ReturnStmt>(b->body_front()))
        {
          return isa<BinaryOperator>(ret->getRetValue()->IgnoreParenImpCasts());
        }
      }
    }
  }
  return false;
}

bool Consumer::layout(ASTContext &ctx, const CXXRecordDecl *map, QualType kt, QualType vt, cmf::MapInfo &info)
{
  bool hasTree = llvm::any_of(map->fields(), [](const FieldDecl *f) {
    return f->getName() == "_M_t" && isStdRecord(f->getType(), "_Rb_tree");
  });
  if (!hasTree || ctx.getTypeSizeInChars(ctx.getRecordType(map)).getQuantity() != 48)
  {
    return false;
  }
  const CXXRecordDecl *pair = nullptr;
  for (const Decl *d : map->decls())
  {
    if (auto *td = dyn_cast<TypedefNameDecl>(d); td && nameOf(td) == "value_type")
    {
      pair = td->getUnderlyingType()->getAsCXXRecordDecl();
    }
  }
  if (!isStdRecord(pair, "pair") || !pair->getDefinition())
  {
    return false;
  }
  pair = pair->getDefinition();
  const ASTRecordLayout &l = ctx.getASTRecordLayout(pair);
  for (const FieldDecl *f : pair->fields())
  {
    unsigned off = 32 + l.getFieldOffset(f->getFieldIndex()) / 8;
    (f->getName() == "first" ? info.d_keyOff : info.d_valOff) = off;
  }
  info.d_keySize = ctx.getTypeSizeInChars(kt).getQuantity();
  info.d_valSize = ctx.getTypeSizeInChars(vt).getQuantity();
  info.d_nodeSize = llvm::alignTo(32 + l.getSize().getQuantity(), 8);
  return true;
}

std::unique_ptr<ASTConsumer> Action::CreateASTConsumer(CompilerInstance &ci, llvm::StringRef)
{
  return std::make_unique<Consumer>(ci, d_trust);
}

bool Action::ParseArgs(const CompilerInstance &ci, const std::vector<std::string> &args)
{
  for (const std::string &a : args)
  {
    if (a == "report")
    {
      cmf::report = true;
    }
    else if (a == "trust-const")
    {
      d_trust = true;
    }
    else
    {
      auto &d = ci.getDiagnostics();
      d.Report(d.getCustomDiagID(DiagnosticsEngine::Error, "const-map-fold: unknown option '%0'")) << a;
      return false;
    }
  }
  return true;
}

} // namespace cmf

static FrontendPluginRegistry::Add<cmf::Action> x("constmapfold", "fold lookups in constant std::map objects");
