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

  IrInterpreter(llvm::Module &Module, uint64_t MaxSteps);

  // Lets the code change this global, and returns the index of its block.
  int allowWrites(llvm::GlobalVariable *Global);

  // Returns nothing if it gave up; failureReason() then says why, unless the
  // only problem is an undefined result.
  std::optional<RuntimeValue> run(llvm::Function *Function, std::vector<RuntimeValue> Arguments);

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

  bool fail(const llvm::Twine &Reason);

  // Memory.
  int addBlock(MemoryBlock::Kind Kind, uint64_t Size);
  int blockFor(llvm::GlobalValue *Global);
  bool writeConstant(MemoryAddress Address, llvm::Constant *Constant);
  bool checkAccess(MemoryAddress Address, uint64_t Size, bool IsWrite);
  bool load(MemoryAddress Address, llvm::Type *Type, RuntimeValue &Result);
  bool store(MemoryAddress Address, llvm::Type *Type, const RuntimeValue &Stored);
  bool copyMemory(MemoryAddress Target, MemoryAddress Source, uint64_t Size);
  bool readBytes(MemoryAddress Address, uint64_t Size, std::string &Bytes);

  // Calls.
  bool call(llvm::CallBase &Call, std::vector<RuntimeValue> &Arguments, RuntimeValue &Result);
  bool callMemoryIntrinsic(llvm::MemIntrinsic &Call, const std::vector<RuntimeValue> &Arguments);
  bool callIntrinsic(llvm::Function *Callee, const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result);
  bool callByName(llvm::Function *Callee, std::vector<RuntimeValue> &Arguments, RuntimeValue &Result);
  bool callHashTablePolicy(const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result);
  bool callByteFunction(llvm::StringRef Name, const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result);
  bool insertTreeNode(bool InsertLeft, MemoryAddress Node, MemoryAddress Parent, MemoryAddress Header);
  bool stepTreeIterator(MemoryAddress Node, bool Forward, RuntimeValue &Result);

  // Execution.
  bool execute(llvm::Function *Function, const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result);
  bool evaluateConstant(llvm::Constant *Constant, RuntimeValue &Result);
  bool evaluateOperand(const ValueMap &Values, llvm::Value *Operand, RuntimeValue &Result);
  bool evaluateInstruction(llvm::Instruction &Inst, const ValueMap &Values, RuntimeValue &Result);
  bool evaluateAddress(llvm::GEPOperator &Address, const ValueMap &Values, RuntimeValue &Result);
  bool evaluateAggregate(llvm::Instruction &Inst, const ValueMap &Values, RuntimeValue &Result);
  bool evaluateComparison(llvm::ICmpInst &Compare, const RuntimeValue &Left, const RuntimeValue &Right,
                          RuntimeValue &Result);
  bool evaluateBinary(llvm::BinaryOperator &Binary, const RuntimeValue &Left, const RuntimeValue &Right,
                      RuntimeValue &Result);
  bool evaluateFloatArithmetic(llvm::BinaryOperator &Binary, const llvm::APInt &Left, const llvm::APInt &Right,
                               RuntimeValue &Result);
  bool evaluateIntegerArithmetic(llvm::BinaryOperator &Binary, const llvm::APInt &Left, const llvm::APInt &Right,
                                 RuntimeValue &Result);
  bool evaluateCast(llvm::CastInst &Cast, const RuntimeValue &Operand, RuntimeValue &Result);
};

} // namespace airec
