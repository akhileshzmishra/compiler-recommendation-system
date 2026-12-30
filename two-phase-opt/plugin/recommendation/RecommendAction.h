// The entry point of the recommend phase, a Clang plugin.
#pragma once
#include <clang/Frontend/FrontendAction.h>
#include <memory>
#include <string>
#include <vector>

namespace airec {

class RecommendAction : public clang::PluginASTAction {
public:
  // Called by Clang; the names are fixed.
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &compiler,
                                                        llvm::StringRef inputFile) override;

  bool ParseArgs(const clang::CompilerInstance &, const std::vector<std::string> &) override { return true; }

  ActionType getActionType() override { return AddBeforeMainAction; }
};

} // namespace airec
