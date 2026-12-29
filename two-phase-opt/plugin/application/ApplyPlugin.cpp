// Apply phase: runs on LLVM IR. This file registers its two passes with LLVM.
#include <llvm/Passes/PassPlugin.h>
#include <two-phase-opt/plugin/application/FreezePass.h>
#include <two-phase-opt/plugin/application/RecommendationPass.h>
using namespace llvm;

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo()
{
  return {LLVM_PLUGIN_API_VERSION, "airec", "1", [](PassBuilder &passBuilder) {
            auto state = std::make_shared<airec::ApplyState>(passBuilder);
            passBuilder.registerPipelineStartEPCallback([state](ModulePassManager &passes, OptimizationLevel level) {
              if (level != OptimizationLevel::O0)
              {
                passes.addPass(airec::RecommendationPass(state));
              }
            });
            passBuilder.registerOptimizerEarlyEPCallback(
                [state](ModulePassManager &passes, OptimizationLevel level, ThinOrFullLTOPhase) {
                  if (level != OptimizationLevel::O0)
                  {
                    passes.addPass(airec::FreezePass(state));
                  }
                });
          }};
}
