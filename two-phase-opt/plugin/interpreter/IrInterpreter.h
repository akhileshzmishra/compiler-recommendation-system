// Runs LLVM IR inside the compiler. Gives up on anything it cannot model
// exactly: unknown calls, exceptions, reads of data that may change, undefined
// behaviour. A result is therefore what the real program would compute.
#pragma once
#include <llvm/ADT/DenseMap.h>
#include <llvm/IR/InstrTypes.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <map>
#include <optional>
#include <string>
#include <two-phase-opt/plugin/interpreter/MemoryAddress.h>
#include <two-phase-opt/plugin/interpreter/MemoryBlock.h>
#include <two-phase-opt/plugin/interpreter/RuntimeValue.h>
#include <utility>
#include <vector>

namespace airec {

class IrInterpreter {
public:
  // A function the program registered to run at exit.
  struct ExitHandler {
    llvm::Function *d_function = nullptr;
    MemoryAddress d_argument{};
  };

  IrInterpreter(llvm::Module &module, uint64_t maxSteps);

  // Lets the code change this global, and returns the index of its block.
  int allowWrites(llvm::GlobalVariable *global);

  // Returns nothing if it gave up; failureReason() then says why, unless the
  // only problem is an undefined result.
  std::optional<RuntimeValue> run(llvm::Function *function, std::vector<RuntimeValue> arguments);

  const std::vector<MemoryBlock> &memory() const { return d_memory; }

  const std::string &failureReason() const { return d_failureReason; }

  uint64_t executedSteps() const { return d_executedSteps; }

  const std::vector<ExitHandler> &exitHandlers() const { return d_exitHandlers; }

  std::vector<ExitHandler> takeExitHandlers() { return std::exchange(d_exitHandlers, {}); }

private:
  using ValueMap = llvm::DenseMap<llvm::Value *, RuntimeValue>;

  llvm::Module &d_module;
  const llvm::DataLayout &d_dataLayout;
  uint64_t d_maxSteps = 0;
  uint64_t d_executedSteps = 0;
  int d_callDepth = 0;
  std::vector<MemoryBlock> d_memory{};
  std::map<llvm::GlobalValue *, int> d_blockOfGlobal{};
  std::vector<ExitHandler> d_exitHandlers{};
  std::string d_failureReason{};

  bool fail(const llvm::Twine &reason);

  // Memory.
  int addBlock(MemoryBlock::Kind kind, uint64_t size);
  int blockFor(llvm::GlobalValue *global);
  bool writeConstant(MemoryAddress address, llvm::Constant *constant);
  bool checkAccess(MemoryAddress address, uint64_t size, bool isWrite);
  bool load(MemoryAddress address, llvm::Type *type, RuntimeValue &result);
  bool store(MemoryAddress address, llvm::Type *type, const RuntimeValue &stored);
  bool copyMemory(MemoryAddress target, MemoryAddress source, uint64_t size);
  bool readBytes(MemoryAddress address, uint64_t size, std::string &bytes);

  // Calls.
  bool call(llvm::CallBase &call, std::vector<RuntimeValue> &arguments, RuntimeValue &result);
  bool callMemoryIntrinsic(llvm::MemIntrinsic &call, const std::vector<RuntimeValue> &arguments);
  bool callIntrinsic(llvm::Function *callee, const std::vector<RuntimeValue> &arguments, RuntimeValue &result);
  bool callByName(llvm::Function *callee, std::vector<RuntimeValue> &arguments, RuntimeValue &result);
  bool callHashTablePolicy(const std::vector<RuntimeValue> &arguments, RuntimeValue &result);
  bool callByteFunction(llvm::StringRef name, const std::vector<RuntimeValue> &arguments, RuntimeValue &result);
  bool insertTreeNode(bool insertLeft, MemoryAddress node, MemoryAddress parent, MemoryAddress header);
  bool stepTreeIterator(MemoryAddress node, bool forward, RuntimeValue &result);

  // Execution.
  bool execute(llvm::Function *function, const std::vector<RuntimeValue> &arguments, RuntimeValue &result);
  bool evaluateConstant(llvm::Constant *constant, RuntimeValue &result);
  bool evaluateOperand(const ValueMap &values, llvm::Value *operand, RuntimeValue &result);
  bool evaluateInstruction(llvm::Instruction &inst, const ValueMap &values, RuntimeValue &result);
  bool evaluateAddress(llvm::GEPOperator &address, const ValueMap &values, RuntimeValue &result);
  bool evaluateAggregate(llvm::Instruction &inst, const ValueMap &values, RuntimeValue &result);
  bool evaluateComparison(llvm::ICmpInst &compare, const RuntimeValue &left, const RuntimeValue &right,
                          RuntimeValue &result);
  bool evaluateBinary(llvm::BinaryOperator &binary, const RuntimeValue &left, const RuntimeValue &right,
                      RuntimeValue &result);
  bool evaluateFloatArithmetic(llvm::BinaryOperator &binary, const llvm::APInt &left, const llvm::APInt &right,
                               RuntimeValue &result);
  bool evaluateIntegerArithmetic(llvm::BinaryOperator &binary, const llvm::APInt &left, const llvm::APInt &right,
                                 RuntimeValue &result);
  bool evaluateCast(llvm::CastInst &cast, const RuntimeValue &operand, RuntimeValue &result);
};

} // namespace airec
