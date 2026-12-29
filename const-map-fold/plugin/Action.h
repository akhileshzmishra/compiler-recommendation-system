// The Clang plugin action: reads the options and starts the Consumer.
#pragma once
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <memory>
#include <string>
#include <vector>

namespace cmf {

class Action : public clang::PluginASTAction {
  bool Trust = false;

protected:
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &CI, llvm::StringRef) override;
  bool ParseArgs(const clang::CompilerInstance &CI, const std::vector<std::string> &Args) override;

  ActionType getActionType() override { return AddBeforeMainAction; }
};

} // namespace cmf
