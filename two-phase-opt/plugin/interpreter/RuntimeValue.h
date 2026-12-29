// The value of one LLVM IR value while the interpreter runs.
#pragma once
#include <llvm/ADT/APInt.h>
#include <two-phase-opt/plugin/interpreter/MemoryAddress.h>
#include <utility>
#include <vector>

namespace airec {

struct RuntimeValue {
  enum class Kind { Poison, Bits, Address, Aggregate }; // Poison also stands for undef

  Kind d_kind = Kind::Poison;
  llvm::APInt d_bits{};
  MemoryAddress d_address{};
  std::vector<RuntimeValue> d_elements{};

  bool isPoison() const { return d_kind == Kind::Poison; }

  bool isBits() const { return d_kind == Kind::Bits; }

  bool isAddress() const { return d_kind == Kind::Address; }

  static RuntimeValue fromBits(llvm::APInt Bits)
  {
    RuntimeValue Result;
    Result.d_kind = Kind::Bits;
    Result.d_bits = std::move(Bits);
    return Result;
  }

  static RuntimeValue fromAddress(MemoryAddress Address)
  {
    RuntimeValue Result;
    Result.d_kind = Kind::Address;
    Result.d_address = Address;
    return Result;
  }

  static RuntimeValue fromElements(std::vector<RuntimeValue> Elements)
  {
    RuntimeValue Result;
    Result.d_kind = Kind::Aggregate;
    Result.d_elements = std::move(Elements);
    return Result;
  }
};

} // namespace airec
