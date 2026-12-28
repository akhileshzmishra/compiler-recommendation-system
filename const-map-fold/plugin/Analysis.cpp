// AST half: find const std::map variables, prove that the initialiser is
// constant and that no code can modify the elements, and record the contents.
// Every rule is an allow-list. Anything not recognised rejects the map.
#include "MapInfo.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclTemplate.h"
#include "clang/AST/ExprCXX.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/ParentMapContext.h"
#include "clang/AST/RecordLayout.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendPluginRegistry.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/StringSwitch.h"
#include <algorithm>
#include <optional>

using namespace clang;

std::vector<cmf::MapInfo> cmf::Folds;
bool cmf::Report = false;

namespace {

using cmf::Component;
using cmf::Kind;

StringRef nameOf(const NamedDecl *D) {
  return D && D->getIdentifier() ? D->getName() : StringRef();
}

bool isStdRecord(const CXXRecordDecl *R, StringRef Name) {
  return R && R->isInStdNamespace() && nameOf(R) == Name;
}
bool isStdRecord(QualType T, StringRef Name) {
  return isStdRecord(T.getNonReferenceType()->getAsCXXRecordDecl(), Name);
}
bool isStdString(QualType T, const ASTContext &C) {
  auto *S = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
      T.getNonReferenceType()->getAsCXXRecordDecl());
  return isStdRecord(S, "basic_string") &&
         S->getTemplateArgs()[0].getAsType()->isCharType() &&
         isStdRecord(S->getTemplateArgs()[1].getAsType(), "char_traits") &&
         isStdRecord(S->getTemplateArgs()[2].getAsType(), "allocator") &&
         C.getTypeSize(C.getTypeDeclType(S)) == 256; // new-ABI libstdc++ layout
}

// Decl::isInStdNamespace looks only at the direct parent, so ask the class.
bool isStdFunction(const FunctionDecl *F) {
  auto *M = dyn_cast<CXXMethodDecl>(F);
  return M ? M->getParent()->isInStdNamespace() : F->isInStdNamespace();
}

// ---------------------------------------------------------------- collection

struct Collector : RecursiveASTVisitor<Collector> {
  bool shouldVisitTemplateInstantiations() const { return true; }
  bool shouldVisitImplicitCode() const { return true; }

  // Uninstantiated templates generate no code.
  bool TraverseDecl(Decl *D) {
    if (D)
      if (auto *DC = dyn_cast<DeclContext>(D))
        if ((isa<FunctionDecl>(D) || isa<CXXRecordDecl>(D)) &&
            DC->isDependentContext())
          return true;
    return RecursiveASTVisitor::TraverseDecl(D);
  }
  bool VisitVarDecl(VarDecl *V) {
    if (V->isThisDeclarationADefinition() == VarDecl::Definition &&
        V->hasGlobalStorage() && !V->getType()->isDependentType() &&
        isStdRecord(V->getType(), "map") && !V->getType()->isReferenceType())
      Maps.push_back(V);
    return true;
  }
  bool VisitDeclRefExpr(DeclRefExpr *E) {
    Refs[E->getDecl()->getCanonicalDecl()].push_back(E);
    return true;
  }
  bool VisitFunctionDecl(FunctionDecl *F) {
    if (F->doesThisDeclarationHaveABody())
      Visited.insert(F);
    return true;
  }

  std::vector<VarDecl *> Maps;
  llvm::DenseMap<const Decl *, std::vector<const DeclRefExpr *>> Refs;
  llvm::DenseSet<const FunctionDecl *> Visited;
};

// -------------------------------------------------------------- escape check

// What a tracked expression refers to.
enum class Track { Map, Elem, ElemPtr, Iter };

class ImmutabilityChecker {
public:
  ImmutabilityChecker(ASTContext &C, Collector &Col) : Ctx(C), Col(Col) {}

  // True if no use of V can lead to a write to an element.
  bool check(const VarDecl *V) {
    taint(V, Track::Map);
    while (!Work.empty()) {
      auto [D, K] = Work.back();
      Work.pop_back();
      auto It = Col.Refs.find(D);
      if (It == Col.Refs.end())
        continue;
      for (const DeclRefExpr *E : It->second)
        if (!usesOk(E, K))
          return false;
    }
    return true;
  }
  SourceLocation Where; // innermost expression that stopped the proof

private:
  ASTContext &Ctx;
  Collector &Col;
  llvm::DenseMap<const Decl *, Track> Seen;
  std::vector<std::pair<const Decl *, Track>> Work;

  bool taint(const ValueDecl *V, Track K) {
    const Decl *D = V->getCanonicalDecl();
    auto [It, New] = Seen.try_emplace(D, K);
    if (New)
      Work.push_back({D, K});
    return New || It->second == K;
  }

  bool usesOk(const Expr *E, Track K) {
    auto Parents = Ctx.getParentMapContext().getParents(*E);
    if (Parents.empty())
      return false;
    for (const DynTypedNode &P : Parents) {
      bool Ok = false;
      if (auto *V = P.get<VarDecl>())
        Ok = bindOk(V, K);
      else if (auto *B = P.get<BindingDecl>())
        Ok = K == Track::Elem && taint(B, K);
      else if (auto *S = P.get<Stmt>())
        Ok = parentOk(E, S, K);
      if (!Ok) {
        if (Where.isInvalid() || Ctx.getSourceManager().isInSystemHeader(Where))
          Where = E->getExprLoc();
        if (getenv("MAPFOLD_DEBUG")) {
          llvm::errs() << "rejected by parent:\n";
          P.dump(llvm::errs(), Ctx);
        }
        return false;
      }
    }
    return true;
  }

  bool bindOk(const VarDecl *V, Track K) {
    if (V->isExternallyVisible())
      return false;
    if (auto *DD = dyn_cast<DecompositionDecl>(V))
      for (const BindingDecl *B : DD->bindings()) {
        if (K != Track::Elem || !taint(B, Track::Elem))
          return false;
        if (const VarDecl *H = B->getHoldingVar())
          if (!taint(H, Track::Elem))
            return false;
      }
    return taint(V, K);
  }

  bool parentOk(const Expr *E, const Stmt *S, Track K) {
    if (isa<CompoundStmt, IfStmt, ForStmt, WhileStmt, DoStmt, LabelStmt,
            CXXForRangeStmt, SwitchCase, SwitchStmt, AttributedStmt>(S))
      return true; // value discarded or already converted
    // Clang shares unchanged nodes between a template and its instantiations.
    // The template itself produces no code; the instantiation is the other
    // parent and is checked separately.
    if (auto *X = dyn_cast<Expr>(S);
        X && (X->isInstantiationDependent() || isa<UnresolvedMemberExpr>(X)))
      return true;
    if (isa<ParenExpr, ExprWithCleanups, CXXBindTemporaryExpr,
            MaterializeTemporaryExpr, ConstantExpr>(S))
      return usesOk(cast<Expr>(S), K);
    if (auto *C = dyn_cast<ImplicitCastExpr>(S)) {
      switch (C->getCastKind()) {
      case CK_LValueToRValue:
        // Reading a scalar copies it. A pointer to an element stays tracked.
        return K == Track::ElemPtr ? usesOk(C, K) : K == Track::Elem;
      case CK_NoOp:
      case CK_UserDefinedConversion:
      case CK_ConstructorConversion:
        return usesOk(C, K);
      default:
        return false;
      }
    }
    if (auto *C = dyn_cast<ExplicitCastExpr>(S))
      return C->getCastKind() == CK_ToVoid;
    if (auto *C = dyn_cast<ConditionalOperator>(S))
      return usesOk(C, K);
    if (auto *B = dyn_cast<BinaryOperator>(S))
      return B->getOpcode() == BO_Comma && (B->getLHS() == E || usesOk(B, K));
    if (auto *M = dyn_cast<MemberExpr>(S))
      return memberOk(M, K);
    if (auto *L = dyn_cast<LambdaExpr>(S)) {
      // Plain captures: uses in the body name the captured variable itself.
      for (auto [Cap, Init] : llvm::zip(L->captures(), L->capture_inits()))
        if (Init && Init->IgnoreParenImpCasts() == E->IgnoreParenImpCasts() &&
            (!Cap.capturesVariable() ||
             cast<VarDecl>(Cap.getCapturedVar())->isInitCapture()))
          return false;
      return isa<DeclRefExpr>(E->IgnoreParenImpCasts());
    }
    if (auto *C = dyn_cast<CXXConstructExpr>(S))
      return constructOk(E, C, K);
    if (auto *C = dyn_cast<CallExpr>(S))
      return argumentOk(E, C, K);
    return false;
  }

  bool memberOk(const MemberExpr *M, Track K) {
    if (auto *F = dyn_cast<FieldDecl>(M->getMemberDecl())) {
      if (!isStdRecord(dyn_cast<CXXRecordDecl>(F->getParent()), "pair"))
        return false;
      if (M->isArrow())
        return K == Track::ElemPtr && usesOk(M, Track::Elem);
      return (K == Track::Elem || K == Track::Iter) && usesOk(M, K);
    }
    auto *Method = dyn_cast<CXXMethodDecl>(M->getMemberDecl());
    if (!Method || !Method->getParent()->isInStdNamespace())
      return false;
    const CXXMemberCallExpr *Call = nullptr;
    const Expr *Cur = M;
    while (!Call) { // skip parentheses between the member and the call
      auto Ps = Ctx.getParentMapContext().getParents(*Cur);
      if (Ps.size() != 1 || !Ps[0].get<Expr>())
        return false;
      const Expr *P = Ps[0].get<Expr>();
      if (!(Call = dyn_cast<CXXMemberCallExpr>(P)) && !isa<ParenExpr>(P))
        return false;
      Cur = P;
    }
    StringRef N = nameOf(Method);
    if (K == Track::Map) {
      if (N == "at")
        return usesOk(Call, Track::Elem);
      return llvm::StringSwitch<bool>(N)
                 .Cases("count", "contains", "size", "empty", "max_size", true)
                 .Default(false) ||
             (llvm::StringSwitch<bool>(N)
                  .Cases("find", "lower_bound", "upper_bound", "equal_range", true)
                  .Cases("begin", "end", "cbegin", "cend", true)
                  .Cases("rbegin", "rend", "crbegin", "crend", true)
                  .Default(false) &&
              usesOk(Call, Track::Iter));
    }
    if (K == Track::Iter) {
      if (N == "base")
        return usesOk(Call, K);
      switch (Method->getOverloadedOperator()) {
      case OO_Star:  return usesOk(Call, Track::Elem);
      case OO_Arrow: return usesOk(Call, Track::ElemPtr);
      default:       return false;
      }
    }
    // Const member of a std::string element that returns a plain value.
    QualType R = Call->getType();
    return K == Track::Elem && Method->isConst() &&
           isStdRecord(Method->getParent(), "basic_string") &&
           Call->isPRValue() &&
           (R->isArithmeticType() || isStdRecord(R, "basic_string"));
  }

  bool constructOk(const Expr *E, const CXXConstructExpr *C, Track K) {
    const CXXConstructorDecl *D = C->getConstructor();
    const CXXRecordDecl *R = D->getParent();
    if (R->isInStdNamespace()) {
      if (K == Track::Iter && C->getNumArgs() == 1 &&
          (nameOf(R) == "_Rb_tree_const_iterator" ||
           nameOf(R) == "reverse_iterator" || nameOf(R) == "pair"))
        return usesOk(C, K);
      if (D->isCopyOrMoveConstructor()) {
        if (K == Track::Map)
          return nameOf(R) == "map";
        if (K == Track::Elem) // copies of a value_type or std::string
          return nameOf(R) == "basic_string" || nameOf(R) == "pair";
      }
    }
    for (unsigned I = 0; I < C->getNumArgs(); ++I)
      if (C->getArg(I) == E)
        return paramOk(D, I, K);
    return false;
  }

  // The argument is bound to a parameter of a function whose body we can see.
  bool paramOk(const FunctionDecl *F, unsigned I, Track K) {
    const FunctionDecl *Def = F->getDefinition();
    if (!Def || !Col.Visited.count(Def) || Def->hasAttr<WeakAttr>() ||
        I >= Def->getNumParams())
      return false;
    if (auto *M = dyn_cast<CXXMethodDecl>(Def); M && M->isVirtual())
      return false;
    return taint(Def->getParamDecl(I), K);
  }

  bool argumentOk(const Expr *E, const CallExpr *C, Track K) {
    const FunctionDecl *F = C->getDirectCallee();
    if (!F)
      return false;
    unsigned Idx = 0;
    while (Idx < C->getNumArgs() && C->getArg(Idx) != E)
      ++Idx;
    if (Idx == C->getNumArgs())
      return false;
    auto *Method = dyn_cast<CXXMethodDecl>(F);
    bool IsMemberOp = isa<CXXOperatorCallExpr>(C) && Method && !Method->isStatic();

    if (isStdFunction(F)) {
      OverloadedOperatorKind O = F->getOverloadedOperator();
      switch (O) {
      case OO_EqualEqual: case OO_ExclaimEqual: case OO_Less: case OO_Greater:
      case OO_LessEqual: case OO_GreaterEqual: case OO_Spaceship:
        return true;
      case OO_LessLess: case OO_Plus: case OO_PlusEqual:
        if (K == Track::Elem)
          return true;
        break;
      case OO_Star:
        if (K == Track::Iter)
          return usesOk(C, Track::Elem);
        break;
      case OO_Arrow:
        if (K == Track::Iter)
          return usesOk(C, Track::ElemPtr);
        break;
      case OO_PlusPlus: case OO_MinusMinus:
        if (K == Track::Iter)
          return usesOk(C, K);
        break;
      case OO_Equal:
        if (K == Track::Elem)
          return Idx == 1 && isStdRecord(Method->getParent(), "basic_string");
        if (K == Track::Iter) {
          auto *L = dyn_cast<DeclRefExpr>(C->getArg(0)->IgnoreParenImpCasts());
          auto *V = L ? dyn_cast<VarDecl>(L->getDecl()) : nullptr;
          return V && !V->isExternallyVisible() && taint(V, K) &&
                 (Idx == 0 || usesOk(C, K));
        }
        return false;
      default:
        break;
      }
      if (K == Track::Elem && nameOf(F) == "get" && Idx == 0) // pair member
        return usesOk(C, K);
      if (K == Track::Elem && Method && !IsMemberOp &&
          llvm::StringSwitch<bool>(nameOf(F))
              .Cases("push_back", "push_front", "append", true)
              .Default(false))
        return true; // these copy their argument
    }
    if (IsMemberOp) {
      if (Idx == 0)
        return false;
      --Idx;
    }
    return paramOk(F, Idx, K);
  }
};

// -------------------------------------------------------------- initialiser

class InitReader {
public:
  explicit InitReader(ASTContext &C) : Ctx(C) {}

  static const Expr *strip(const Expr *E) {
    while (true) {
      const Expr *N = E->IgnoreParens();
      if (auto *X = dyn_cast<FullExpr>(N))
        N = X->getSubExpr();
      else if (auto *X = dyn_cast<MaterializeTemporaryExpr>(N))
        N = X->getSubExpr();
      else if (auto *X = dyn_cast<CXXBindTemporaryExpr>(N))
        N = X->getSubExpr();
      else if (auto *X = dyn_cast<CastExpr>(N);
               X && (X->getCastKind() == CK_NoOp ||
                     X->getCastKind() == CK_ConstructorConversion))
        N = X->getSubExpr();
      if (N == E)
        return E;
      E = N;
    }
  }

  bool supported(QualType T, bool Key) {
    T = T.getCanonicalType().getUnqualifiedType();
    if (T->isIntegralOrEnumerationType())
      return !T->isBitIntType() && Ctx.getTypeSize(T) <= 64;
    if (isStdString(T, Ctx))
      return true;
    if (Key)
      return false;
    return T->isSpecificBuiltinType(BuiltinType::Float) ||
           T->isSpecificBuiltinType(BuiltinType::Double) || isCharPtr(T);
  }

  static bool isCharPtr(QualType T) {
    return T->isPointerType() && T->getPointeeType()->isCharType() &&
           T->getPointeeType().isConstQualified();
  }

  std::optional<Component> fromAPValue(const APValue &V, QualType To) {
    Component C;
    if (To->isIntegralOrEnumerationType() && V.isInt()) {
      C.Bits = Ctx.getTypeSize(To);
      C.Int = To->isBooleanType()
                  ? V.getInt() != 0
                  : V.getInt().extOrTrunc(C.Bits).getZExtValue();
      return C;
    }
    if (To->isRealFloatingType()) {
      const llvm::fltSemantics &Sem = Ctx.getFloatTypeSemantics(To);
      llvm::APFloat F(Sem);
      bool Lost;
      if (V.isFloat()) {
        F = V.getFloat();
        F.convert(Sem, llvm::APFloat::rmNearestTiesToEven, &Lost);
      } else if (V.isInt()) {
        F.convertFromAPInt(V.getInt(), V.getInt().isSigned(),
                           llvm::APFloat::rmNearestTiesToEven);
      } else
        return std::nullopt;
      C.K = Ctx.getTypeSize(To) == 32 ? Kind::Float : Kind::Double;
      C.Int = F.bitcastToAPInt().getZExtValue();
      return C;
    }
    if (isCharPtr(To) && V.isLValue()) {
      if (V.isNullPointer()) {
        C.K = Kind::NullPtr;
        return C;
      }
      auto *Base = V.getLValueBase().dyn_cast<const Expr *>();
      auto *SL = dyn_cast_or_null<StringLiteral>(Base);
      if (!SL || SL->getCharByteWidth() != 1 || !V.getLValueOffset().isZero())
        return std::nullopt;
      C.K = Kind::CStr;
      C.Str = SL->getBytes().str();
      return C;
    }
    return std::nullopt;
  }

  std::optional<APValue> evaluate(const Expr *E) {
    Expr::EvalResult R;
    if (E->isValueDependent() || !E->EvaluateAsRValue(R, Ctx) ||
        R.HasSideEffects || R.HasUndefinedBehavior)
      return std::nullopt;
    return R.Val;
  }

  std::optional<Component> read(const Expr *E, QualType To) {
    To = To.getCanonicalType().getUnqualifiedType();
    E = strip(E);
    if (!isStdString(To, Ctx)) {
      if (auto *SL = dyn_cast<StringLiteral>(E)) {
        if (!isCharPtr(To) || SL->getCharByteWidth() != 1)
          return std::nullopt;
        Component C;
        C.K = Kind::CStr;
        C.Str = SL->getBytes().str();
        return C;
      }
      auto V = evaluate(E);
      return V ? fromAPValue(*V, To) : std::nullopt;
    }
    // std::string: from a const char* constant, or nested copies of one.
    Component C;
    C.K = Kind::StdString;
    if (auto *CE = dyn_cast<CXXConstructExpr>(E)) {
      if (!isStdString(CE->getType(), Ctx))
        return std::nullopt;
      if (CE->getNumArgs() == 0)
        return C;
      for (unsigned I = 1; I < CE->getNumArgs(); ++I)
        if (!isa<CXXDefaultArgExpr>(CE->getArg(I)))
          return std::nullopt;
      if (!CE->getConstructor()->isCopyOrMoveConstructor() &&
          !isCharPtr(CE->getConstructor()->getParamDecl(0)->getType()))
        return std::nullopt;
      return read(CE->getArg(0), To);
    }
    if (auto *X = dyn_cast<ImplicitCastExpr>(E);
        X && X->getCastKind() == CK_ArrayToPointerDecay)
      return read(X->getSubExpr(), To);
    std::optional<Component> P;
    if (isa<StringLiteral>(E) || isCharPtr(E->getType()))
      P = read(E, Ctx.getPointerType(Ctx.CharTy.withConst()));
    if (!P || P->K != Kind::CStr)
      return std::nullopt;
    C.Str = P->Str.substr(0, P->Str.find('\0')); // strlen semantics
    return C;
  }

  std::optional<std::pair<Component, Component>>
  readPair(const Expr *E, QualType KT, QualType VT) {
    E = strip(E);
    if (!isStdString(KT, Ctx) && !isStdString(VT, Ctx)) {
      auto V = evaluate(E);
      if (!V || !V->isStruct() || V->getStructNumFields() != 2)
        return std::nullopt;
      auto A = fromAPValue(V->getStructField(0), KT);
      auto B = fromAPValue(V->getStructField(1), VT);
      if (!A || !B)
        return std::nullopt;
      return std::make_pair(*A, *B);
    }
    auto *CE = dyn_cast<CXXConstructExpr>(E);
    if (!CE || !isStdRecord(CE->getType(), "pair"))
      return std::nullopt;
    if (CE->getNumArgs() == 1 && CE->getConstructor()->isCopyOrMoveConstructor())
      return readPair(CE->getArg(0), KT, VT);
    if (CE->getNumArgs() != 2)
      return std::nullopt;
    auto A = read(CE->getArg(0), KT);
    auto B = read(CE->getArg(1), VT);
    if (!A || !B)
      return std::nullopt;
    return std::make_pair(*A, *B);
  }

  bool readMap(const Expr *E, QualType KT, QualType VT, cmf::MapInfo &Info) {
    if (!E)
      return false;
    E = strip(E);
    auto *CE = dyn_cast<CXXConstructExpr>(E);
    if (!CE || !isStdRecord(CE->getType(), "map"))
      return false;
    if (CE->getNumArgs() == 1 && CE->getConstructor()->isCopyOrMoveConstructor())
      return readMap(CE->getArg(0), KT, VT, Info);
    if (CE->getNumArgs() == 0)
      return true;
    for (unsigned I = 1; I < CE->getNumArgs(); ++I)
      if (!isa<CXXDefaultArgExpr>(CE->getArg(I)))
        return false;
    auto *IL = dyn_cast<CXXStdInitializerListExpr>(strip(CE->getArg(0)));
    if (!IL)
      return false;
    auto *List = dyn_cast<InitListExpr>(strip(IL->getSubExpr()));
    if (!List || List->hasArrayFiller())
      return false;
    for (const Expr *Elem : List->inits()) {
      auto P = readPair(Elem, KT, VT);
      if (!P)
        return false;
      Info.Elems.push_back(*P);
    }
    // std::map order, first duplicate wins.
    bool Signed = KT->isSignedIntegerOrEnumerationType();
    auto Less = [&](const auto &A, const auto &B) {
      if (A.first.K == Kind::StdString)
        return A.first.Str < B.first.Str;
      if (!Signed)
        return A.first.Int < B.first.Int;
      return llvm::SignExtend64(A.first.Int, A.first.Bits) <
             llvm::SignExtend64(B.first.Int, B.first.Bits);
    };
    std::stable_sort(Info.Elems.begin(), Info.Elems.end(), Less);
    Info.Elems.erase(std::unique(Info.Elems.begin(), Info.Elems.end(),
                                 [&](const auto &A, const auto &B) {
                                   return !Less(A, B) && !Less(B, A);
                                 }),
                     Info.Elems.end());
    return true;
  }

private:
  ASTContext &Ctx;
};

// ----------------------------------------------------------------- consumer

class Consumer : public ASTConsumer {
public:
  Consumer(CompilerInstance &CI, bool Trust) : CI(CI), Trust(Trust) {}

  void HandleTranslationUnit(ASTContext &Ctx) override {
    cmf::Folds.clear();
    if (CI.getDiagnostics().hasErrorOccurred())
      return;
    const TargetInfo &T = Ctx.getTargetInfo();
    if (T.getPointerWidth(LangAS::Default) != 64 || T.isBigEndian())
      return;
    Collector Col;
    Col.TraverseDecl(Ctx.getTranslationUnitDecl());
    for (VarDecl *V : Col.Maps) {
      cmf::MapInfo Info;
      SourceLocation Loc = V->getLocation();
      std::string Why = examine(Ctx, Col, V, Info, Loc);
      if (Why.empty())
        cmf::Folds.push_back(std::move(Info));
      else
        remark(Loc, "'" + V->getNameAsString() + "' left alone: " + Why);
    }
  }

private:
  CompilerInstance &CI;
  bool Trust;

  void remark(SourceLocation L, const std::string &Msg) {
    if (!cmf::Report)
      return;
    auto &D = CI.getDiagnostics();
    D.Report(L, D.getCustomDiagID(DiagnosticsEngine::Remark, "const-map-fold: %0"))
        << Msg;
  }

  std::string examine(ASTContext &Ctx, Collector &Col, VarDecl *V,
                      cmf::MapInfo &Info, SourceLocation &Loc) {
    QualType MT = V->getType().getCanonicalType();
    if (!MT.isConstQualified() || MT.isVolatileQualified())
      return "not const";
    if (V->getTLSKind() != VarDecl::TLS_None)
      return "thread_local";
    if (V->isInline() || V->isTemplated() ||
        V->getTemplateSpecializationKind() != TSK_Undeclared)
      return "inline or template variable, shared with other files";
    for (const Attr *A : V->attrs())
      if (!isa<UnusedAttr, UsedAttr>(A))
        return "has an attribute that may affect placement or order";
    if (!Trust && V->isExternallyVisible())
      return "visible to other files, which could change an element";

    auto *Map = cast<ClassTemplateSpecializationDecl>(MT->getAsCXXRecordDecl());
    const TemplateArgumentList &Args = Map->getTemplateArgs();
    QualType KT = Args[0].getAsType().getCanonicalType();
    QualType VT = Args[1].getAsType().getCanonicalType();
    InitReader Reader(Ctx);
    if (VT.hasQualifiers() || !Reader.supported(KT, true) ||
        !Reader.supported(VT, false))
      return "key or value type is not supported yet";
    if (!comparatorOk(Args[2].getAsType(), KT))
      return "comparator is not the built-in std::less<Key>";
    if (!isStdRecord(Args[3].getAsType(), "allocator"))
      return "custom allocator";
    if (!layout(Ctx, Map, KT, VT, Info))
      return "standard library layout is not the libstdc++ one";
    if (!Reader.readMap(V->getInit(), KT, VT, Info))
      return "initialiser is not a constant list";
    if (!Trust) {
      ImmutabilityChecker C(Ctx, Col);
      if (!C.check(V)) {
        Loc = C.Where;
        return "cannot prove this use never changes an element";
      }
    }
    ASTNameGenerator Names(Ctx);
    Info.Name = Names.getName(V);
    Info.StaticLocal = V->isStaticLocal();
    for (const CXXMethodDecl *M : Map->methods()) {
      if (!M->isConst() || M->getNumParams() != 1)
        continue;
      auto O = llvm::StringSwitch<int>(nameOf(M))
                   .Case("at", int(cmf::Op::At))
                   .Case("find", int(cmf::Op::Find))
                   .Case("count", int(cmf::Op::Count))
                   .Case("contains", int(cmf::Op::Contains))
                   .Default(-1);
      if (O >= 0)
        Info.Methods[Names.getName(M)] = cmf::Op(O);
    }
    return "";
  }

  // std::less<Key> itself, not specialised, comparing with the built-in '<'.
  static bool comparatorOk(QualType Cmp, QualType KT) {
    auto *R = dyn_cast_or_null<ClassTemplateSpecializationDecl>(
        Cmp->getAsCXXRecordDecl());
    if (!isStdRecord(R, "less") ||
        R->getSpecializationKind() != TSK_ImplicitInstantiation ||
        R->getTemplateArgs()[0].getAsType().getCanonicalType() !=
            KT.getUnqualifiedType())
      return false;
    if (!KT->isEnumeralType())
      return true;
    for (const CXXMethodDecl *M : R->methods()) // an enum may overload '<'
      if (M->getOverloadedOperator() == OO_Call && M->getDefinition())
        if (auto *B = dyn_cast_or_null<CompoundStmt>(M->getDefinition()->getBody());
            B && B->size() == 1)
          if (auto *Ret = dyn_cast<ReturnStmt>(B->body_front()))
            return isa<BinaryOperator>(Ret->getRetValue()->IgnoreParenImpCasts());
    return false;
  }

  static bool layout(ASTContext &Ctx, const CXXRecordDecl *Map, QualType KT,
                     QualType VT, cmf::MapInfo &Info) {
    bool HasTree = llvm::any_of(Map->fields(), [](const FieldDecl *F) {
      return F->getName() == "_M_t" &&
             isStdRecord(F->getType(), "_Rb_tree");
    });
    if (!HasTree || Ctx.getTypeSizeInChars(Ctx.getRecordType(Map)).getQuantity() != 48)
      return false;
    const CXXRecordDecl *Pair = nullptr;
    for (const Decl *D : Map->decls())
      if (auto *TD = dyn_cast<TypedefNameDecl>(D);
          TD && nameOf(TD) == "value_type")
        Pair = TD->getUnderlyingType()->getAsCXXRecordDecl();
    if (!isStdRecord(Pair, "pair") || !Pair->getDefinition())
      return false;
    Pair = Pair->getDefinition();
    const ASTRecordLayout &L = Ctx.getASTRecordLayout(Pair);
    for (const FieldDecl *F : Pair->fields()) {
      unsigned Off = 32 + L.getFieldOffset(F->getFieldIndex()) / 8;
      (F->getName() == "first" ? Info.KeyOff : Info.ValOff) = Off;
    }
    Info.KeySize = Ctx.getTypeSizeInChars(KT).getQuantity();
    Info.ValSize = Ctx.getTypeSizeInChars(VT).getQuantity();
    Info.NodeSize = llvm::alignTo(32 + L.getSize().getQuantity(), 8);
    return true;
  }
};

class Action : public PluginASTAction {
  bool Trust = false;

protected:
  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &CI,
                                                 llvm::StringRef) override {
    return std::make_unique<Consumer>(CI, Trust);
  }
  bool ParseArgs(const CompilerInstance &CI,
                 const std::vector<std::string> &Args) override {
    for (const std::string &A : Args) {
      if (A == "report")
        cmf::Report = true;
      else if (A == "trust-const")
        Trust = true;
      else {
        auto &D = CI.getDiagnostics();
        D.Report(D.getCustomDiagID(DiagnosticsEngine::Error,
                                   "const-map-fold: unknown option '%0'"))
            << A;
        return false;
      }
    }
    return true;
  }
  ActionType getActionType() override { return AddBeforeMainAction; }
};

} // namespace

static FrontendPluginRegistry::Add<Action>
    X("constmapfold", "fold lookups in constant std::map objects");
