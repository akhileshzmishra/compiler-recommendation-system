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
  bool TraverseDecl(clang::Decl *declaration);
  bool VisitVarDecl(clang::VarDecl *variable);
  bool VisitDeclRefExpr(clang::DeclRefExpr *reference);
  bool VisitFunctionDecl(clang::FunctionDecl *function);

  std::vector<clang::VarDecl *> d_maps;
  llvm::DenseMap<const clang::Decl *, std::vector<const clang::DeclRefExpr *>> d_references;
  llvm::DenseSet<const clang::FunctionDecl *> d_visitedFunctions;
};

} // namespace cmf
