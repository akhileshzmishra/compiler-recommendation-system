// Finds the std::map variables of a file and every use of each variable.
#pragma once
#include <clang/AST/RecursiveASTVisitor.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/DenseSet.h>
#include <vector>

namespace cmf {

struct Collector : clang::RecursiveASTVisitor<Collector> {
  bool shouldVisitTemplateInstantiations() const { return true; }

  bool shouldVisitImplicitCode() const { return true; }

  // Uninstantiated templates generate no code.
  bool TraverseDecl(clang::Decl *d);
  bool VisitVarDecl(clang::VarDecl *v);
  bool VisitDeclRefExpr(clang::DeclRefExpr *e);
  bool VisitFunctionDecl(clang::FunctionDecl *f);

  std::vector<clang::VarDecl *> d_maps;
  llvm::DenseMap<const clang::Decl *, std::vector<const clang::DeclRefExpr *>> d_refs;
  llvm::DenseSet<const clang::FunctionDecl *> d_visited;
};

} // namespace cmf
