#include <clang/Frontend/FrontendPluginRegistry.h>
#include <two-phase-opt/plugin/recommendation/DeclarationAnnotator.h>
#include <two-phase-opt/plugin/recommendation/RecommendAction.h>

namespace airec {

std::unique_ptr<clang::ASTConsumer> RecommendAction::CreateASTConsumer(clang::CompilerInstance &Compiler,
                                                                       llvm::StringRef)
{
  return std::make_unique<DeclarationAnnotator>(Compiler);
}

} // namespace airec

static clang::FrontendPluginRegistry::Add<airec::RecommendAction>
    PluginRegistration("airec", "attach optimisation recommendations");
