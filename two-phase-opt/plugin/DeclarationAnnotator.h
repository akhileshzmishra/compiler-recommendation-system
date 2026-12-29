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
  explicit DeclarationAnnotator(clang::CompilerInstance &Compiler);

  // Called by Clang; the names are fixed.
  bool HandleTopLevelDecl(clang::DeclGroupRef Group) override;
  // Member functions defined inside their class do not reach HandleTopLevelDecl.
  void HandleInlineFunctionDefinition(clang::FunctionDecl *Function) override;
  void HandleTranslationUnit(clang::ASTContext &Context) override;

private:
  // What the model will be shown about one declaration.
  struct Request {
    const clang::FunctionDecl *d_function = nullptr; // null for a variable
    llvm::json::Object d_description{};
  };

  clang::CompilerInstance &d_compiler;
  std::unique_ptr<clang::MangleContext> d_mangler{};
  bool d_isReporting = false;
  llvm::StringMap<std::vector<llvm::json::Object>> d_recommendations{}; // by symbol
  std::unique_ptr<llvm::raw_fd_ostream> d_requestFile{};                // null if no requests are wanted
  std::vector<Request> d_requests{};

  void report(const llvm::Twine &Message) const;
  void loadRecommendations(const std::string &Path);
  void visitDeclaration(clang::Decl *Declaration);
  void processDeclaration(clang::ValueDecl *Declaration);
  bool isSupported(const clang::ValueDecl *Declaration) const;
  std::string mangledName(const clang::ValueDecl *Declaration) const;
  void addRequest(const clang::ValueDecl *Declaration, llvm::StringRef Symbol, llvm::StringRef SourceHash,
                  llvm::StringRef Source);
  void attachRecommendation(clang::ValueDecl *Declaration, const llvm::json::Object &Recommendation);
};

} // namespace airec
