#include <clang/Frontend/CompilerInstance.h>
#include <const-map-fold/plugin/Action.h>
#include <const-map-fold/plugin/Consumer.h>
#include <const-map-fold/plugin/MapInfo.h>

using namespace clang;

namespace cmf {

std::unique_ptr<ASTConsumer> Action::CreateASTConsumer(CompilerInstance &compiler, llvm::StringRef)
{
  return std::make_unique<Consumer>(compiler, d_trust);
}

bool Action::ParseArgs(const CompilerInstance &compiler, const std::vector<std::string> &arguments)
{
  for (const std::string &argument : arguments)
  {
    if (argument == "report")
    {
      cmf::report = true;
    }
    else if (argument == "trust-const")
    {
      d_trust = true;
    }
    else
    {
      auto &diagEngine = compiler.getDiagnostics();
      diagEngine.Report(diagEngine.getCustomDiagID(DiagnosticsEngine::Error, "const-map-fold: unknown option '%0'"))
          << argument;
      return false;
    }
  }
  return true;
}

} // namespace cmf

static FrontendPluginRegistry::Add<cmf::Action> registration("constmapfold",
                                                             "fold lookups in constant std::map objects");
