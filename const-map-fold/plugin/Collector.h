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
  bool TraverseDecl(clang::Decl *D);
  bool VisitVarDecl(clang::VarDecl *V);
  bool VisitDeclRefExpr(clang::DeclRefExpr *E);
  bool VisitFunctionDecl(clang::FunctionDecl *F);

  std::vector<clang::VarDecl *> Maps;
  llvm::DenseMap<const clang::Decl *, std::vector<const clang::DeclRefExpr *>> Refs;
  llvm::DenseSet<const clang::FunctionDecl *> Visited;
};

} // namespace cmf
