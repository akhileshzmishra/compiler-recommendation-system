// Apply phase: runs on LLVM IR. This file registers its two passes with LLVM.
#include <llvm/Passes/PassPlugin.h>
#include <two-phase-opt/plugin/application/FreezePass.h>
#include <two-phase-opt/plugin/application/RecommendationPass.h>
using namespace llvm;

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo()
{
  return {LLVM_PLUGIN_API_VERSION, "airec", "1", [](PassBuilder &PassBuilder) {
            auto State = std::make_shared<airec::ApplyState>(PassBuilder);
            PassBuilder.registerPipelineStartEPCallback([State](ModulePassManager &Passes, OptimizationLevel Level) {
              if (Level != OptimizationLevel::O0)
              {
                Passes.addPass(airec::RecommendationPass(State));
              }
            });
            PassBuilder.registerOptimizerEarlyEPCallback(
                [State](ModulePassManager &Passes, OptimizationLevel Level, ThinOrFullLTOPhase) {
                  if (Level != OptimizationLevel::O0)
                  {
                    Passes.addPass(airec::FreezePass(State));
                  }
                });
          }};
}
