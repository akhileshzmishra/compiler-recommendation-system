// Recommend phase: runs on Clang's AST, after semantic analysis and before IR exists.
//  - AIREC_REQUESTS=<file>: write one JSON object per function and global
//    variable, which is what the model is shown.
//  - AIREC_RECS=<file>: read the model's recommendations and attach each one to
//    its declaration as an annotate attribute. Clang carries those into IR.
// Nothing here is trusted later on: the apply phase proves or guards every one.
#pragma once
#include <clang/AST/ASTConsumer.h>
#include <clang/AST/Mangle.h>
#include <clang/Frontend/CompilerInstance.h>
#include <llvm/ADT/StringMap.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/raw_ostream.h>
#include <memory>
#include <string>
#include <vector>

namespace airec {

class DeclarationAnnotator : public clang::ASTConsumer {
public:
  explicit DeclarationAnnotator(clang::CompilerInstance &compiler);

  // Called by Clang; the names are fixed.
  bool HandleTopLevelDecl(clang::DeclGroupRef group) override;
  // Member functions defined inside their class do not reach HandleTopLevelDecl.
  void HandleInlineFunctionDefinition(clang::FunctionDecl *function) override;
  void HandleTranslationUnit(clang::ASTContext &context) override;

private:
  // What the model will be shown about one declaration.
  struct Request {
    const clang::FunctionDecl *d_function = nullptr; // null for a variable
    llvm::json::Object d_description{};
  };

  clang::CompilerInstance &d_compiler;
  std::unique_ptr<clang::MangleContext> d_mangler{};
  llvm::StringMap<std::vector<llvm::json::Object>> d_recommendations{}; // by symbol
  std::unique_ptr<llvm::raw_fd_ostream> d_requestFile{};                // null if no requests are wanted
  std::vector<Request> d_requests{};

  static void report(const llvm::Twine &message);
  void loadRecommendations(const std::string &path);
  void visitDeclaration(clang::Decl *declaration);
  void processDeclaration(clang::ValueDecl *declaration);
  bool isSupported(const clang::ValueDecl *declaration) const;
  std::string mangledName(const clang::ValueDecl *declaration) const;
  void addRequest(const clang::ValueDecl *declaration, llvm::StringRef symbol, llvm::StringRef sourceHash,
                  llvm::StringRef source);
  void attachRecommendation(clang::ValueDecl *declaration, const llvm::json::Object &recommendation);
};

} // namespace airec
