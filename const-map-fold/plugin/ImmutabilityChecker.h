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
  ImmutabilityChecker(clang::ASTContext &context, Collector &collector) : d_context(context), d_collector(collector) {}

  // True if no use of variable can lead to a write to an element.
  bool check(const clang::VarDecl *variable);
  clang::SourceLocation d_failureLocation; // innermost expression that stopped the proof

private:
  clang::ASTContext &d_context;
  Collector &d_collector;
  llvm::DenseMap<const clang::Decl *, Track> d_seen;
  std::vector<std::pair<const clang::Decl *, Track>> d_workList;

  bool taint(const clang::ValueDecl *value, Track track);

  bool usesOk(const clang::Expr *expression, Track track);

  bool bindOk(const clang::VarDecl *variable, Track track);

  bool parentOk(const clang::Expr *expression, const clang::Stmt *statement, Track track);

  bool memberOk(const clang::MemberExpr *member, Track track);

  bool constructOk(const clang::Expr *expression, const clang::CXXConstructExpr *construct, Track track);

  // The argument is bound to a parameter of a function whose body we can see.
  bool paramOk(const clang::FunctionDecl *function, unsigned index, Track track);

  bool argumentOk(const clang::Expr *expression, const clang::CallExpr *call, Track track);
};

} // namespace cmf
