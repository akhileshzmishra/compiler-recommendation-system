// Symbolic execution of one integer function. Used by ProofUtil::whyNotEquivalent.
#pragma once
#include <llvm/ADT/APInt.h>
#include <llvm/IR/Function.h>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <z3++.h>

namespace airec {

// z3::expr members have no default: an expression needs a Z3 context.
struct SymbolicValue {
  z3::expr d_value;
  z3::expr d_isPoison;
};

// One way the function can end, and the condition under which it does.
struct PathOutcome {
  z3::expr d_condition;
  z3::expr d_isUndefined;
  std::optional<SymbolicValue> d_returnValue{}; // empty if the path never returns
};

class SymbolicExecutor {
public:
  // solverLimit is a step count, not a time limit, so builds repeat.
  SymbolicExecutor(z3::context &context, std::vector<z3::expr> arguments, unsigned solverLimit)
      : d_context(context), d_arguments(std::move(arguments)), d_solverLimit(solverLimit),
        d_true(context.bool_val(true)), d_false(context.bool_val(false))
  {
  }

  // Follows every path. On failure, failureReason() says why.
  bool run(llvm::Function *subject);

  const std::vector<PathOutcome> &outcomes() const { return d_outcomes; }

  const std::string &failureReason() const { return d_failureReason; }

private:
  using ValueMap = std::map<llvm::Value *, SymbolicValue>;

  // A path that is still being followed.
  struct PathState {
    llvm::BasicBlock *d_block = nullptr;
    llvm::BasicBlock *d_previousBlock = nullptr;
    ValueMap d_values{};
    z3::expr d_condition;
    z3::expr d_isUndefined;
  };

  z3::context &d_context;
  std::vector<z3::expr> d_arguments{};
  std::vector<PathOutcome> d_outcomes{};
  std::string d_failureReason{};
  unsigned d_solverLimit = 0;
  z3::expr d_true;
  z3::expr d_false;

  bool fail(const llvm::Twine &reason);
  z3::check_result checkSatisfiable(const z3::expr &condition);
  bool lookUp(const ValueMap &values, llvm::Value *operand, std::optional<SymbolicValue> &result);

  z3::expr makeConstant(const llvm::APInt &value);

  z3::expr boolToBit(z3::expr condition) { return z3::ite(condition, d_context.bv_val(1, 1), d_context.bv_val(0, 1)); }

  z3::expr countOnes(z3::expr value, unsigned width);
  z3::expr countZeros(z3::expr value, unsigned width, bool leading);
};

} // namespace airec
