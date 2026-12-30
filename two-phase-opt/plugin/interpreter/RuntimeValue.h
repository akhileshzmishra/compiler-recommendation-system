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

  static RuntimeValue fromBits(llvm::APInt bits)
  {
    RuntimeValue result;
    result.d_kind = Kind::Bits;
    result.d_bits = std::move(bits);
    return result;
  }

  static RuntimeValue fromAddress(MemoryAddress address)
  {
    RuntimeValue result;
    result.d_kind = Kind::Address;
    result.d_address = address;
    return result;
  }

  static RuntimeValue fromElements(std::vector<RuntimeValue> elements)
  {
    RuntimeValue result;
    result.d_kind = Kind::Aggregate;
    result.d_elements = std::move(elements);
    return result;
  }
};

} // namespace airec
