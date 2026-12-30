// The Clang plugin action: reads the options and starts the Consumer.
#pragma once
#include <clang/Frontend/FrontendPluginRegistry.h>
#include <memory>
#include <string>
#include <vector>

namespace cmf {

class Action : public clang::PluginASTAction {
  bool d_trust = false;

protected:
  std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &compiler, llvm::StringRef) override;
  bool ParseArgs(const clang::CompilerInstance &compiler, const std::vector<std::string> &arguments) override;

  ActionType getActionType() override { return AddBeforeMainAction; }
};

} // namespace cmf
