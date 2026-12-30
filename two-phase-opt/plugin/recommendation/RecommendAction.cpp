#include <clang/Frontend/FrontendPluginRegistry.h>
#include <two-phase-opt/plugin/recommendation/DeclarationAnnotator.h>
#include <two-phase-opt/plugin/recommendation/RecommendAction.h>

namespace airec {

std::unique_ptr<clang::ASTConsumer> RecommendAction::CreateASTConsumer(clang::CompilerInstance &compiler,
                                                                       llvm::StringRef)
{
  return std::make_unique<DeclarationAnnotator>(compiler);
}

} // namespace airec

static clang::FrontendPluginRegistry::Add<airec::RecommendAction>
    pluginRegistration("airec", "attach optimisation recommendations");
