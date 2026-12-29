// Recommend phase: runs on Clang's AST, after semantic analysis and before IR exists.
//  - AIREC_REQUESTS=<file>: write one JSON object per function and global
//    variable, which is what the model is shown.
//  - AIREC_RECS=<file>: read the model's recommendations and attach each one to
//    its declaration as an annotate attribute. Clang carries those into IR.
// Nothing here is trusted later on: the apply phase proves or guards every one.
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/Attr.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendPluginRegistry.h"
#include "clang/Lex/Lexer.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MD5.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Process.h"
using namespace clang;
namespace json = llvm::json;

namespace {
class Recommend : public ASTConsumer {
  CompilerInstance &CI;
  std::unique_ptr<MangleContext> Mangler;
  llvm::StringMap<std::vector<json::Object>> Recs;
  std::unique_ptr<llvm::raw_fd_ostream> Requests;
  bool Report;
  std::vector<std::pair<const FunctionDecl *, json::Object>> Asked;

  void note(llvm::Twine T) {
    if (Report)
      llvm::errs() << "recommend: " << T << "\n";
  }

  void handle(NamedDecl *D) {
    auto &SM = CI.getSourceManager();
    if (D->isInvalidDecl() || !SM.isInMainFile(SM.getExpansionLoc(D->getLocation())))
      return;
    auto *FD = dyn_cast<FunctionDecl>(D);
    auto *VD = dyn_cast<VarDecl>(D);
    if (FD ? (!FD->doesThisDeclarationHaveABody() || FD->isDependentContext() ||
              isa<CXXConstructorDecl, CXXDestructorDecl>(FD))
           : !(VD && VD->hasGlobalStorage() && VD->hasInit() &&
               !VD->getType()->isDependentType()))
      return;
    std::string Sym;
    llvm::raw_string_ostream OS(Sym);
    if (Mangler->shouldMangleDeclName(D))
      Mangler->mangleName(FD ? GlobalDecl(FD) : GlobalDecl(VD), OS);
    else
      OS << D->getName();
    StringRef Text = Lexer::getSourceText(
        CharSourceRange::getTokenRange(D->getSourceRange()), SM, CI.getLangOpts());
    std::string Hash = llvm::toHex(llvm::MD5::hash(llvm::arrayRefFromStringRef(Text)), true).substr(0, 12);
    if (Requests) {
      json::Object O{{"symbol", Sym},
                     {"name", D->getQualifiedNameAsString()},
                     {"is", FD ? "function" : "variable"},
                     {"type", cast<ValueDecl>(D)->getType().getAsString()},
                     {"source_hash", Hash},
                     {"source", llvm::json::fixUTF8(Text)}};
      if (VD) {
        O["const"] = VD->getType().isConstQualified();
        O["private_to_file"] = !VD->isExternallyVisible();
      }
      Asked.push_back({FD ? FD->getCanonicalDecl() : nullptr, std::move(O)});
    }
    auto It = Recs.find(Sym);
    if (It == Recs.end())
      return;
    for (json::Object &R : It->second) {
      auto H = R.getString("source_hash");
      if (!H || *H != Hash) {
        note(Sym + ": ignored, the source changed since the recommendation was made");
        continue;
      }
      json::Object Attached(R);
      // `this` and split arguments shift positions in the IR, so the apply phase finds the parameter by name.
      if (auto P = R.getInteger("param"); FD && P && *P >= 0 && uint64_t(*P) < FD->getNumParams())
        Attached["param_name"] = FD->getParamDecl(*P)->getName();
      std::string S = "airec:";
      llvm::raw_string_ostream(S) << json::Value(std::move(Attached));
      D->addAttr(AnnotateAttr::CreateImplicit(CI.getASTContext(), S, nullptr, 0));
    }
  }

public:
  Recommend(CompilerInstance &CI)
      : CI(CI), Mangler(ItaniumMangleContext::create(CI.getASTContext(), CI.getDiagnostics())),
        Report(llvm::sys::Process::GetEnv("AIREC_REPORT").has_value()) {
    if (auto P = llvm::sys::Process::GetEnv("AIREC_REQUESTS")) {
      std::error_code EC;
      Requests = std::make_unique<llvm::raw_fd_ostream>(*P, EC);
    }
    auto P = llvm::sys::Process::GetEnv("AIREC_RECS");
    if (!P)
      return;
    auto Buf = llvm::MemoryBuffer::getFile(*P);
    if (!Buf) {
      note("no recommendation file " + *P);
      return;
    }
    auto V = json::parse((*Buf)->getBuffer());
    if (!V) {
      note("recommendation file is not valid JSON, ignored: " + toString(V.takeError()));
      return;
    }
    if (auto *A = V->getAsArray())
      for (json::Value &E : *A)
        if (auto *O = E.getAsObject())
          if (auto S = O->getString("symbol"))
            Recs[*S].push_back(*O);
  }
  bool HandleTopLevelDecl(DeclGroupRef G) override {
    for (Decl *D : G)
      walk(D);
    return true;
  }
  // Member functions defined inside their class do not reach HandleTopLevelDecl.
  void HandleInlineFunctionDefinition(FunctionDecl *D) override {
    if (isa<CXXMethodDecl>(D)) handle(D);
  }
  // Constant arguments seen at calls in this file, as {"param": {"value": count}}.
  struct Calls : RecursiveASTVisitor<Calls> {
    ASTContext &C;
    std::map<const FunctionDecl *, std::map<unsigned, std::map<int64_t, int64_t>>> Seen;
    std::map<const FunctionDecl *, int64_t> Total;
    Calls(ASTContext &C) : C(C) {}
    bool VisitCallExpr(CallExpr *E) {
      auto *F = E->getDirectCallee();
      if (!F || E->isTypeDependent() || E->isValueDependent() || isa<CXXOperatorCallExpr>(E)) return true;
      F = F->getCanonicalDecl();
      ++Total[F];
      for (unsigned I = 0; I < E->getNumArgs(); I++) {
        Expr::EvalResult R;
        const Expr *A = E->getArg(I);
        if (A->getType()->isIntegralOrEnumerationType() && !A->isValueDependent() && A->EvaluateAsInt(R, C) && R.Val.getInt().getSignificantBits() <= 64)
          ++Seen[F][I][R.Val.getInt().getExtValue()];
      }
      return true;
    }
  };
  void HandleTranslationUnit(ASTContext &C) override {
    if (!Requests) return;
    Calls V(C);
    V.TraverseDecl(C.getTranslationUnitDecl());
    for (auto &[F, O] : Asked) {
      if (F && V.Total.count(F)) {
        json::Object Args;
        for (auto &[I, M] : V.Seen[F]) {
          json::Object Vals;
          for (auto &[Val, N] : M) Vals[std::to_string(Val)] = N;
          Args[std::to_string(I)] = std::move(Vals);
        }
        O["calls_in_file"] = V.Total[F];
        if (!Args.empty()) O["constant_arguments"] = std::move(Args);
      }
      *Requests << json::Value(std::move(O)) << "\n";
    }
  }
  void walk(Decl *D) {
    if (auto *DC = dyn_cast<NamespaceDecl>(D)) {
      for (Decl *C : DC->decls())
        walk(C);
    } else if (isa<FunctionDecl, VarDecl>(D)) {
      handle(cast<NamedDecl>(D));
    }
  }
};

struct Action : PluginASTAction {
  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &CI, StringRef) override {
    return std::make_unique<Recommend>(CI);
  }
  bool ParseArgs(const CompilerInstance &, const std::vector<std::string> &) override { return true; }
  ActionType getActionType() override { return AddBeforeMainAction; }
};
} // namespace
static FrontendPluginRegistry::Add<Action> X("airec", "attach optimisation recommendations");
