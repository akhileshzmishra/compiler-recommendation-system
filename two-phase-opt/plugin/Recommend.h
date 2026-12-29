// The recommend phase: describes declarations and attaches recommendations to them.
#pragma once
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/Mangle.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendPluginRegistry.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/Support/JSON.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace airec {

class Recommend : public clang::ASTConsumer {
  clang::CompilerInstance &CI;
  std::unique_ptr<clang::MangleContext> Mangler;
  llvm::StringMap<std::vector<llvm::json::Object>> Recs;
  std::unique_ptr<llvm::raw_fd_ostream> Requests;
  bool Report;
  std::vector<std::pair<const clang::FunctionDecl *, llvm::json::Object>> Asked;

  void note(llvm::Twine T);

  void handle(clang::NamedDecl *D);

public:
  Recommend(clang::CompilerInstance &CI);
  bool HandleTopLevelDecl(clang::DeclGroupRef G) override;
  // Member functions defined inside their class do not reach HandleTopLevelDecl.
  void HandleInlineFunctionDefinition(clang::FunctionDecl *D) override;
  // Constant arguments seen at calls in this file, as {"param": {"value": count}}.
  struct Calls : clang::RecursiveASTVisitor<Calls> {
    clang::ASTContext &C;
    std::map<const clang::FunctionDecl *, std::map<unsigned, std::map<int64_t, int64_t>>> Seen;
    std::map<const clang::FunctionDecl *, int64_t> Total;
    Calls(clang::ASTContext &C) : C(C) {}
    bool VisitCallExpr(clang::CallExpr *E);
  };
  void HandleTranslationUnit(clang::ASTContext &C) override;
  void walk(clang::Decl *D);
};

struct Action : clang::PluginASTAction {
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &CI, llvm::StringRef) override;
  bool ParseArgs(const clang::CompilerInstance &, const std::vector<std::string> &) override { return true; }
  ActionType getActionType() override { return AddBeforeMainAction; }
};

} // namespace airec
