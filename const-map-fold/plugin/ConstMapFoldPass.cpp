#include <const-map-fold/plugin/ConstMapFoldPass.h>
#include <const-map-fold/plugin/MapInfo.h>
#include <const-map-fold/plugin/Rewriter.h>
#include <llvm/IR/Module.h>
#include <llvm/Passes/PassBuilder.h>
#if __has_include(<llvm/Passes/PassPlugin.h>)
#include <llvm/Passes/PassPlugin.h>
#endif

using namespace llvm;

namespace cmf {

PreservedAnalyses ConstMapFoldPass::run(Module &module, ModuleAnalysisManager &)
{
  if (cmf::folds.empty())
  {
    return PreservedAnalyses::all();
  }
  for (const MapInfo &info : cmf::folds)
  {
    Rewriter(module, info).run();
  }
  cmf::folds.clear();
  return PreservedAnalyses::none();
}

} // namespace cmf

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo()
{
  return {LLVM_PLUGIN_API_VERSION, "ConstMapFold", "0.1", [](PassBuilder &passBuilder) {
            passBuilder.registerPipelineStartEPCallback([](ModulePassManager &passManager, OptimizationLevel) {
              passManager.addPass(cmf::ConstMapFoldPass());
            });
          }};
}
