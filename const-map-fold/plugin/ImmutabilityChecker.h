// Proves that no code can modify the elements of a map.
#pragma once
#include "const-map-fold/plugin/Collector.h"
#include <utility>
#include <vector>

namespace cmf {

// What a tracked expression refers to.
enum class Track { Map, Elem, ElemPtr, Iter };

class ImmutabilityChecker {
public:
  ImmutabilityChecker(clang::ASTContext &C, Collector &Col) : Ctx(C), Col(Col) {}

  // True if no use of V can lead to a write to an element.
  bool check(const clang::VarDecl *V);
  clang::SourceLocation Where; // innermost expression that stopped the proof

private:
  clang::ASTContext &Ctx;
  Collector &Col;
  llvm::DenseMap<const clang::Decl *, Track> Seen;
  std::vector<std::pair<const clang::Decl *, Track>> Work;

  bool taint(const clang::ValueDecl *V, Track K);

  bool usesOk(const clang::Expr *E, Track K);

  bool bindOk(const clang::VarDecl *V, Track K);

  bool parentOk(const clang::Expr *E, const clang::Stmt *S, Track K);

  bool memberOk(const clang::MemberExpr *M, Track K);

  bool constructOk(const clang::Expr *E, const clang::CXXConstructExpr *C, Track K);

  // The argument is bound to a parameter of a function whose body we can see.
  bool paramOk(const clang::FunctionDecl *F, unsigned I, Track K);

  bool argumentOk(const clang::Expr *E, const clang::CallExpr *C, Track K);
};

} // namespace cmf
