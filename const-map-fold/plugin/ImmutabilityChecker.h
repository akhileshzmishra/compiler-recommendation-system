// Proves that no code can modify the elements of a map.
#pragma once
#include <const-map-fold/plugin/Collector.h>
#include <utility>
#include <vector>

namespace cmf {

// What a tracked expression refers to.
enum class Track { Map, Elem, ElemPtr, Iter };

class ImmutabilityChecker {
public:
  ImmutabilityChecker(clang::ASTContext &c, Collector &col) : d_ctx(c), d_col(col) {}

  // True if no use of v can lead to a write to an element.
  bool check(const clang::VarDecl *v);
  clang::SourceLocation d_where; // innermost expression that stopped the proof

private:
  clang::ASTContext &d_ctx;
  Collector &d_col;
  llvm::DenseMap<const clang::Decl *, Track> d_seen;
  std::vector<std::pair<const clang::Decl *, Track>> d_work;

  bool taint(const clang::ValueDecl *v, Track k);

  bool usesOk(const clang::Expr *e, Track k);

  bool bindOk(const clang::VarDecl *v, Track k);

  bool parentOk(const clang::Expr *e, const clang::Stmt *s, Track k);

  bool memberOk(const clang::MemberExpr *m, Track k);

  bool constructOk(const clang::Expr *e, const clang::CXXConstructExpr *c, Track k);

  // The argument is bound to a parameter of a function whose body we can see.
  bool paramOk(const clang::FunctionDecl *f, unsigned i, Track k);

  bool argumentOk(const clang::Expr *e, const clang::CallExpr *c, Track k);
};

} // namespace cmf
