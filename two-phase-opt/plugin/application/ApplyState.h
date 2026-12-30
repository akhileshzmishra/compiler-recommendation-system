// Shared by the two passes of the apply phase.
#pragma once
#include <llvm/IR/ValueHandle.h>
#include <llvm/Passes/PassBuilder.h>
#include <vector>

namespace airec {

// An object that RecommendationPass accepted for FreezePass to handle later.
struct PendingFreeze {
  llvm::WeakTrackingVH d_object{};
  llvm::WeakTrackingVH d_initializer{};
};

struct ApplyState {
  explicit ApplyState(llvm::PassBuilder &passBuilder) : d_passBuilder(passBuilder) {}

  llvm::PassBuilder &d_passBuilder;
  std::vector<PendingFreeze> d_pendingFreezes{};
};

} // namespace airec
