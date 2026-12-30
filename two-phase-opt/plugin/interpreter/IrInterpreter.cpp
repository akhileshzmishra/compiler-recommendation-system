#include <llvm/ADT/APSInt.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IntrinsicInst.h>
#include <two-phase-opt/plugin/interpreter/IrInterpreter.h>
#include <unordered_map> // for std::__detail::_Prime_rehash_policy
using namespace llvm;

namespace airec {

IrInterpreter::IrInterpreter(Module &module, uint64_t maxSteps)
    : d_module(module), d_dataLayout(module.getDataLayout()), d_maxSteps(maxSteps)
{
  addBlock(MemoryBlock::Kind::Null, 0);
}

bool IrInterpreter::fail(const Twine &reason)
{
  if (d_failureReason.empty())
  {
    d_failureReason = reason.str();
  }
  return false;
}

// --- memory -----------------------------------------------------------------

int IrInterpreter::addBlock(MemoryBlock::Kind kind, uint64_t size)
{
  MemoryBlock &added = d_memory.emplace_back();
  added.d_kind = kind;
  added.d_bytes.resize(size);
  added.d_isInitialized.assign(size, 0);
  return int(d_memory.size()) - 1;
}

int IrInterpreter::blockFor(GlobalValue *global)
{
  auto found = d_blockOfGlobal.find(global);
  if (found != d_blockOfGlobal.end())
  {
    return found->second;
  }
  auto *variable = dyn_cast<GlobalVariable>(global);
  uint64_t size = variable && variable->getValueType()->isSized()
                      ? uint64_t(d_dataLayout.getTypeAllocSize(variable->getValueType()))
                      : 0;
  int index = addBlock(variable ? MemoryBlock::Kind::Global : MemoryBlock::Kind::Function, size);
  d_blockOfGlobal[global] = index;
  d_memory[index].d_global = global;
  // Only truly constant data may be read; other globals can change at run time.
  if (variable && variable->getValueType()->isSized() && variable->isConstant() &&
      variable->hasDefinitiveInitializer() && !writeConstant({index, 0}, variable->getInitializer()))
  {
    d_memory[index].d_isInitialized.assign(size, 0);
  }
  return index;
}

int IrInterpreter::allowWrites(GlobalVariable *global)
{
  int index = blockFor(global);
  if (!global->hasDefinitiveInitializer() || !writeConstant({index, 0}, global->getInitializer()))
  {
    fail("its starting value is unknown");
  }
  d_memory[index].d_isWritable = true;
  return index;
}

bool IrInterpreter::writeConstant(MemoryAddress address, Constant *constant)
{
  Type *type = constant->getType();
  if (isa<UndefValue>(constant))
  {
    return true;
  }
  if (constant->isNullValue())
  {
    auto &isInitialized = d_memory[address.d_block].d_isInitialized;
    std::fill_n(isInitialized.begin() + address.d_offset, uint64_t(d_dataLayout.getTypeStoreSize(type)), 1);
    return true;
  }
  if (auto *structType = dyn_cast<StructType>(type))
  {
    const StructLayout *layout = d_dataLayout.getStructLayout(structType);
    for (unsigned index = 0; index < structType->getNumElements(); index++)
    {
      if (!writeConstant(address.advancedBy(layout->getElementOffset(index)), constant->getAggregateElement(index)))
      {
        return false;
      }
    }
    return true;
  }
  if (auto *array = dyn_cast<ArrayType>(type))
  {
    uint64_t elementSize = d_dataLayout.getTypeAllocSize(array->getElementType());
    for (unsigned index = 0; index < array->getNumElements(); index++)
    {
      if (!writeConstant(address.advancedBy(index * elementSize), constant->getAggregateElement(index)))
      {
        return false;
      }
    }
    return true;
  }
  RuntimeValue written;
  if (!evaluateConstant(constant, written))
  {
    return false;
  }
  bool wasWritable = d_memory[address.d_block].d_isWritable;
  d_memory[address.d_block].d_isWritable = true;
  bool stored = store(address, type, written);
  d_memory[address.d_block].d_isWritable = wasWritable;
  return stored;
}

bool IrInterpreter::checkAccess(MemoryAddress address, uint64_t size, bool isWrite)
{
  const MemoryBlock &block = d_memory[address.d_block];
  if (block.d_kind == MemoryBlock::Kind::Null || block.d_kind == MemoryBlock::Kind::Function || block.d_isFreed ||
      address.d_offset < 0 || uint64_t(address.d_offset) + size > block.size())
  {
    return fail("an invalid memory access");
  }
  if (isWrite && block.d_kind == MemoryBlock::Kind::Global && !block.d_isWritable)
  {
    return fail("it writes to another global variable");
  }
  return true;
}

static bool isSupportedInMemory(Type *type)
{
  return type->isIntegerTy() || type->isPointerTy() || type->isFloatTy() || type->isDoubleTy();
}

bool IrInterpreter::load(MemoryAddress address, Type *type, RuntimeValue &result)
{
  if (!isSupportedInMemory(type))
  {
    return fail("a load of an unsupported type");
  }
  const int64_t size = uint64_t(d_dataLayout.getTypeStoreSize(type));
  if (!checkAccess(address, size, false))
  {
    return false;
  }
  const MemoryBlock &block = d_memory[address.d_block];
  if (block.d_kind == MemoryBlock::Kind::Global && !block.d_isWritable)
  {
    auto *global = cast<GlobalVariable>(block.d_global);
    if (!global->isConstant() || !global->hasDefinitiveInitializer())
    {
      return fail("it reads a global variable that may change");
    }
  }
  auto slot = block.d_pointers.lower_bound(address.d_offset - (MemoryBlock::d_pointerSize - 1));
  if (slot != block.d_pointers.end() && slot->first < address.d_offset + size)
  {
    if (slot->first != address.d_offset || size != MemoryBlock::d_pointerSize)
    {
      return fail("it reads part of a pointer");
    }
    result = RuntimeValue::fromAddress(slot->second);
    return true;
  }
  APInt bits(size * 8, 0);
  for (int64_t index = 0; index < size; index++)
  {
    if (!block.d_isInitialized[address.d_offset + index])
    {
      result = RuntimeValue();
      return true;
    }
    bits.insertBits(APInt(8, block.d_bytes[address.d_offset + index]), index * 8);
  }
  if (type->isPointerTy())
  {
    if (!bits.isZero())
    {
      return fail("an integer used as a pointer");
    }
    result = RuntimeValue::fromAddress({});
    return true;
  }
  result = RuntimeValue::fromBits(type->isIntegerTy() ? bits.trunc(type->getIntegerBitWidth()) : bits);
  return true;
}

bool IrInterpreter::store(MemoryAddress address, Type *type, const RuntimeValue &stored)
{
  if (!isSupportedInMemory(type))
  {
    return fail("a store of an unsupported type");
  }
  const int64_t size = uint64_t(d_dataLayout.getTypeStoreSize(type));
  if (!checkAccess(address, size, true))
  {
    return false;
  }
  MemoryBlock &block = d_memory[address.d_block];
  const int64_t end = address.d_offset + size;
  auto slot = block.d_pointers.lower_bound(address.d_offset - (MemoryBlock::d_pointerSize - 1));
  while (slot != block.d_pointers.end() && slot->first < end)
  {
    if (slot->first < address.d_offset || slot->first + MemoryBlock::d_pointerSize > end)
    {
      return fail("it overwrites part of a pointer");
    }
    slot = block.d_pointers.erase(slot);
  }
  if (stored.isAddress() && !stored.d_address.isNull())
  {
    if (size != MemoryBlock::d_pointerSize)
    {
      return fail("it stores part of a pointer");
    }
    block.d_pointers[address.d_offset] = stored.d_address;
  }
  if (stored.isAddress() && stored.d_address.isNull() && stored.d_address.d_offset)
  {
    return fail("an integer used as a pointer");
  }
  APInt bits = stored.isBits() ? stored.d_bits.zext(std::max<unsigned>(size * 8, stored.d_bits.getBitWidth()))
                               : APInt(size * 8, 0);
  for (int64_t index = 0; index < size; index++)
  {
    block.d_bytes[address.d_offset + index] = bits.extractBitsAsZExtValue(8, index * 8);
    block.d_isInitialized[address.d_offset + index] = !stored.isPoison();
  }
  return true;
}

bool IrInterpreter::copyMemory(MemoryAddress target, MemoryAddress source, uint64_t size)
{
  if (!size)
  {
    return true;
  }
  if (!checkAccess(source, size, false) || !checkAccess(target, size, true))
  {
    return false;
  }
  const MemoryBlock &sourceBlock = d_memory[source.d_block];
  if (sourceBlock.d_kind == MemoryBlock::Kind::Global && !sourceBlock.d_isWritable &&
      !cast<GlobalVariable>(sourceBlock.d_global)->isConstant())
  {
    return fail("it reads a global variable that may change");
  }
  // Does either end of the range fall inside a pointer?
  auto cutsPointer = [&](MemoryAddress start) {
    const auto &pointers = d_memory[start.d_block].d_pointers;
    const int64_t end = start.d_offset + int64_t(size), overlap = MemoryBlock::d_pointerSize - 1;
    auto cutAtEnd = pointers.lower_bound(end - overlap);
    return pointers.lower_bound(start.d_offset - overlap) != pointers.lower_bound(start.d_offset) ||
           (cutAtEnd != pointers.end() && cutAtEnd->first < end);
  };
  if (cutsPointer(source) || cutsPointer(target))
  {
    return fail("it copies part of a pointer");
  }
  // Copied out first, because the two ranges may overlap.
  auto firstByte = sourceBlock.d_bytes.begin() + source.d_offset;
  auto firstFlag = sourceBlock.d_isInitialized.begin() + source.d_offset;
  std::vector<uint8_t> bytes(firstByte, firstByte + size);
  std::vector<char> isInitialized(firstFlag, firstFlag + size);
  std::vector<std::pair<int64_t, MemoryAddress>> pointers;
  for (auto slot = sourceBlock.d_pointers.lower_bound(source.d_offset);
       slot != sourceBlock.d_pointers.end() && slot->first < source.d_offset + int64_t(size); ++slot)
  {
    pointers.push_back({slot->first - source.d_offset, slot->second});
  }
  MemoryBlock &targetBlock = d_memory[target.d_block];
  targetBlock.d_pointers.erase(targetBlock.d_pointers.lower_bound(target.d_offset),
                               targetBlock.d_pointers.lower_bound(target.d_offset + int64_t(size)));
  std::copy(bytes.begin(), bytes.end(), targetBlock.d_bytes.begin() + target.d_offset);
  std::copy(isInitialized.begin(), isInitialized.end(), targetBlock.d_isInitialized.begin() + target.d_offset);
  for (auto &[offset, pointer] : pointers)
  {
    targetBlock.d_pointers[target.d_offset + offset] = pointer;
  }
  return true;
}

bool IrInterpreter::readBytes(MemoryAddress address, uint64_t size, std::string &bytes)
{
  for (uint64_t index = 0; index < size; index++)
  {
    RuntimeValue byte;
    if (!load(address.advancedBy(index), Type::getInt8Ty(d_module.getContext()), byte))
    {
      return false;
    }
    if (!byte.isBits())
    {
      return fail("uninitialised data");
    }
    bytes.push_back(byte.d_bits.getZExtValue());
  }
  return true;
}

// --- calls ------------------------------------------------------------------

namespace {

// Node layout in libstdc++'s red-black tree. The colour is at offset 0.
enum TreeField { ParentField = 8, LeftField = 16, RightField = 24 };

enum TreeColour { Red = 0, Black = 1 };

bool allBits(const std::vector<RuntimeValue> &arguments, unsigned count)
{
  return std::all_of(arguments.begin(), arguments.begin() + count,
                     [](const RuntimeValue &argument) { return argument.isBits(); });
}

} // namespace

// libstdc++'s tree insertion lives in its shared library, so it is modelled here.
bool IrInterpreter::insertTreeNode(bool insertLeft, MemoryAddress node, MemoryAddress parent, MemoryAddress header)
{
  Type *pointerType = PointerType::getUnqual(d_module.getContext());
  Type *colourType = Type::getInt32Ty(d_module.getContext());
  bool isValid = true;
  auto getField = [&](MemoryAddress owner, int field) {
    RuntimeValue loaded;
    isValid = isValid && load(owner.advancedBy(field), pointerType, loaded) && loaded.isAddress();
    return loaded.d_address;
  };
  auto setField = [&](MemoryAddress owner, int field, MemoryAddress target) {
    isValid = isValid && store(owner.advancedBy(field), pointerType, RuntimeValue::fromAddress(target));
  };
  auto getColour = [&](MemoryAddress owner) -> uint64_t {
    RuntimeValue loaded;
    isValid = isValid && load(owner, colourType, loaded) && loaded.isBits();
    return isValid ? loaded.d_bits.getZExtValue() : uint64_t(Black);
  };
  auto setColour = [&](MemoryAddress owner, TreeColour colour) {
    isValid = isValid && store(owner, colourType, RuntimeValue::fromBits(APInt(32, colour)));
  };
  setField(node, ParentField, parent);
  setField(node, LeftField, {});
  setField(node, RightField, {});
  setColour(node, Red);
  if (insertLeft)
  {
    setField(parent, LeftField, node);
    if (parent == header)
    {
      setField(header, ParentField, node);
      setField(header, RightField, node);
    }
    else if (parent == getField(header, LeftField))
    {
      setField(header, LeftField, node);
    }
  }
  else
  {
    setField(parent, RightField, node);
    if (parent == getField(header, RightField))
    {
      setField(header, RightField, node);
    }
  }
  // The child of top on side childSide moves up and takes top's place.
  auto rotate = [&](MemoryAddress top, int childSide, int otherSide) {
    MemoryAddress child = getField(top, childSide), moved = getField(child, otherSide);
    setField(top, childSide, moved);
    if (!moved.isNull())
    {
      setField(moved, ParentField, top);
    }
    MemoryAddress above = getField(top, ParentField);
    setField(child, ParentField, above);
    if (top == getField(header, ParentField))
    {
      setField(header, ParentField, child);
    }
    else if (top == getField(above, LeftField))
    {
      setField(above, LeftField, child);
    }
    else
    {
      setField(above, RightField, child);
    }
    setField(child, otherSide, top);
    setField(top, ParentField, child);
  };
  while (isValid && !(node == getField(header, ParentField)) && getColour(getField(node, ParentField)) == Red)
  {
    MemoryAddress nodeParent = getField(node, ParentField), grandparent = getField(nodeParent, ParentField);
    int side = nodeParent == getField(grandparent, LeftField) ? LeftField : RightField;
    int otherSide = side == LeftField ? RightField : LeftField;
    MemoryAddress uncle = getField(grandparent, otherSide);
    if (!uncle.isNull() && getColour(uncle) == Red)
    {
      setColour(nodeParent, Black);
      setColour(uncle, Black);
      setColour(grandparent, Red);
      node = grandparent;
    }
    else
    {
      if (node == getField(nodeParent, otherSide))
      {
        node = nodeParent;
        rotate(node, otherSide, side);
      }
      setColour(getField(node, ParentField), Black);
      MemoryAddress top = getField(getField(node, ParentField), ParentField);
      setColour(top, Red);
      rotate(top, side, otherSide);
    }
  }
  if (isValid)
  {
    setColour(getField(header, ParentField), Black);
  }
  return isValid || fail("a malformed tree");
}

bool IrInterpreter::stepTreeIterator(MemoryAddress node, bool forward, RuntimeValue &result)
{
  Type *pointerType = PointerType::getUnqual(d_module.getContext());
  bool isValid = true;
  auto getField = [&](MemoryAddress owner, int field) {
    RuntimeValue loaded;
    isValid = isValid && load(owner.advancedBy(field), pointerType, loaded) && loaded.isAddress();
    return loaded.d_address;
  };
  const int side = forward ? RightField : LeftField, otherSide = forward ? LeftField : RightField;
  if (!forward)
  { // stepping back from the header gives the rightmost node
    RuntimeValue colour;
    if (!load(node, Type::getInt32Ty(d_module.getContext()), colour) || !colour.isBits())
    {
      return fail("a malformed tree");
    }
    if (colour.d_bits == Red && getField(getField(node, ParentField), ParentField) == node)
    {
      result = RuntimeValue::fromAddress(getField(node, RightField));
      return isValid;
    }
  }
  MemoryAddress child = getField(node, side);
  if (!child.isNull())
  {
    while (isValid && !getField(child, otherSide).isNull())
    {
      child = getField(child, otherSide);
    }
    node = child;
  }
  else
  {
    MemoryAddress above = getField(node, ParentField);
    while (isValid && node == getField(above, side))
    {
      node = above;
      above = getField(above, ParentField);
    }
    if (!forward || !(getField(node, RightField) == above))
    {
      node = above;
    }
  }
  result = RuntimeValue::fromAddress(node);
  return isValid || fail("a malformed tree");
}

bool IrInterpreter::callMemoryIntrinsic(MemIntrinsic &call, const std::vector<RuntimeValue> &arguments)
{
  const RuntimeValue &target = arguments[0], &source = arguments[1], &length = arguments[2];
  if (call.isVolatile() || !target.isAddress() || !length.isBits())
  {
    return fail("an unsupported memory operation");
  }
  const uint64_t size = length.d_bits.getZExtValue();
  if (isa<MemTransferInst>(call))
  {
    return source.isAddress() ? copyMemory(target.d_address, source.d_address, size) : fail("a bad copy");
  }
  if (!size)
  {
    return true;
  }
  if (!checkAccess(target.d_address, size, true))
  {
    return false;
  }
  auto &pointers = d_memory[target.d_address.d_block].d_pointers; // whole pointers inside the range go first
  const int64_t end = target.d_address.d_offset + int64_t(size);
  for (auto slot = pointers.lower_bound(target.d_address.d_offset);
       slot != pointers.end() && slot->first + MemoryBlock::d_pointerSize <= end;)
  {
    slot = pointers.erase(slot);
  }
  for (uint64_t index = 0; index < size; index++)
  {
    if (!store(target.d_address.advancedBy(index), Type::getInt8Ty(d_module.getContext()), source))
    {
      return false;
    }
  }
  return true;
}

bool IrInterpreter::callIntrinsic(Function *callee, const std::vector<RuntimeValue> &arguments, RuntimeValue &result)
{
  const Intrinsic::ID id = callee->getIntrinsicID();
  switch (id)
  {
  case Intrinsic::lifetime_start:
  case Intrinsic::lifetime_end:
  case Intrinsic::assume:
  case Intrinsic::dbg_value:
  case Intrinsic::dbg_declare:
  case Intrinsic::experimental_noalias_scope_decl:
  case Intrinsic::invariant_start:
  case Intrinsic::invariant_end: return true;
  case Intrinsic::expect: result = arguments[0]; return true;
  case Intrinsic::umax:
  case Intrinsic::umin:
  case Intrinsic::smax:
  case Intrinsic::smin: {
    if (!allBits(arguments, 2))
    {
      return arguments[0].isAddress() || arguments[1].isAddress() ? fail("min or max of a pointer") : true;
    }
    const APInt &left = arguments[0].d_bits, &right = arguments[1].d_bits;
    bool takeLeft = id == Intrinsic::umax   ? left.uge(right)
                    : id == Intrinsic::umin ? left.ule(right)
                    : id == Intrinsic::smax ? left.sge(right)
                                            : left.sle(right);
    result = takeLeft ? arguments[0] : arguments[1];
    return true;
  }
  case Intrinsic::ctpop: {
    if (!allBits(arguments, 1))
    {
      return fail("an unsupported intrinsic");
    }
    const APInt &operand = arguments[0].d_bits;
    result = RuntimeValue::fromBits(APInt(operand.getBitWidth(), operand.popcount()));
    return true;
  }
  case Intrinsic::ctlz:
  case Intrinsic::cttz: {
    if (!allBits(arguments, 1) || arguments[0].d_bits.isZero())
    {
      return fail("an unsupported intrinsic");
    }
    const APInt &operand = arguments[0].d_bits;
    unsigned zeros = id == Intrinsic::ctlz ? operand.countl_zero() : operand.countr_zero();
    result = RuntimeValue::fromBits(APInt(operand.getBitWidth(), zeros));
    return true;
  }
  case Intrinsic::abs:
    if (!allBits(arguments, 1) || arguments[0].d_bits.isMinSignedValue())
    {
      return fail("an unsupported intrinsic");
    }
    result = RuntimeValue::fromBits(arguments[0].d_bits.abs());
    return true;
  case Intrinsic::fshl:
  case Intrinsic::fshr: {
    if (!allBits(arguments, 3))
    {
      return fail("an unsupported intrinsic");
    }
    const APInt &high = arguments[0].d_bits, &low = arguments[1].d_bits;
    const unsigned width = high.getBitWidth(), amount = arguments[2].d_bits.urem(width);
    if (!amount)
    {
      result = id == Intrinsic::fshl ? arguments[0] : arguments[1];
      return true;
    }
    const unsigned leftShift = id == Intrinsic::fshl ? amount : width - amount;
    result = RuntimeValue::fromBits(high.shl(leftShift) | low.lshr(width - leftShift));
    return true;
  }
  default: return fail("the intrinsic " + callee->getName());
  }
}

bool IrInterpreter::callHashTablePolicy(const std::vector<RuntimeValue> &arguments, RuntimeValue &result)
{
#ifdef __GLIBCXX__
  // The table sizes come from the same library the program will link against.
  Type *sizeType = Type::getInt64Ty(d_module.getContext());
  RuntimeValue maxLoad, nextResize;
  if (!arguments[0].isAddress())
  {
    return fail("a malformed hash table");
  }
  const MemoryAddress policy = arguments[0].d_address, nextResizeField = policy.advancedBy(8);
  if (!load(policy, Type::getFloatTy(d_module.getContext()), maxLoad) || !maxLoad.isBits() ||
      !load(nextResizeField, sizeType, nextResize) || !nextResize.isBits())
  {
    return fail("a malformed hash table");
  }
  std::__detail::_Prime_rehash_policy rehashPolicy(maxLoad.d_bits.bitsToFloat());
  rehashPolicy._M_next_resize = nextResize.d_bits.getZExtValue();
  for (unsigned index = 1; index < arguments.size(); index++)
  {
    if (!arguments[index].isBits())
    {
      return fail("a malformed hash table");
    }
  }
  auto getNumber = [&](unsigned index) { return arguments[index].d_bits.getZExtValue(); };
  if (arguments.size() == 2)
  {
    result = RuntimeValue::fromBits(APInt(64, rehashPolicy._M_next_bkt(getNumber(1))));
  }
  else
  {
    auto [needsRehash, bucketCount] = rehashPolicy._M_need_rehash(getNumber(1), getNumber(2), getNumber(3));
    result = RuntimeValue::fromElements({RuntimeValue::fromBits(APInt(8, needsRehash)),
                                         RuntimeValue::fromBits(APInt(64, needsRehash ? bucketCount : 0))});
  }
  return store(nextResizeField, sizeType, RuntimeValue::fromBits(APInt(64, rehashPolicy._M_next_resize)));
#else
  return fail("a hash table from another standard library");
#endif
}

bool IrInterpreter::callByteFunction(StringRef name, const std::vector<RuntimeValue> &arguments, RuntimeValue &result)
{
  if (!arguments[0].isAddress())
  {
    return fail("a bad library call");
  }
  const MemoryAddress first = arguments[0].d_address;
  auto getNumber = [&](unsigned index) { return arguments[index].d_bits.getZExtValue(); };
  std::string firstBytes, secondBytes;
  if (name == "strlen")
  {
    do
    {
      if (!readBytes(first.advancedBy(firstBytes.size()), 1, firstBytes))
      {
        return false;
      }
    } while (firstBytes.back());
    result = RuntimeValue::fromBits(APInt(64, firstBytes.size() - 1));
    return true;
  }
  if (name == "memchr")
  {
    return fail("a call to memchr");
  }
  if (name == "_ZSt11_Hash_bytesPKvmm")
  {
    if (!arguments[1].isBits() || !arguments[2].isBits() || !readBytes(first, getNumber(1), firstBytes))
    {
      return fail("a bad hash call");
    }
    result = RuntimeValue::fromBits(APInt(64, std::_Hash_bytes(firstBytes.data(), firstBytes.size(), getNumber(2))));
    return true;
  }
  // memcmp and bcmp
  if (!arguments[1].isAddress() || !arguments[2].isBits() || !readBytes(first, getNumber(2), firstBytes) ||
      !readBytes(arguments[1].d_address, getNumber(2), secondBytes))
  {
    return fail("a bad library call");
  }
  int order = firstBytes.compare(secondBytes);
  result = RuntimeValue::fromBits(APInt(32, order < 0 ? -1 : order > 0, true));
  return true;
}

bool IrInterpreter::callByName(Function *callee, std::vector<RuntimeValue> &arguments, RuntimeValue &result)
{
  const uint64_t maxAllocation = 1u << 24;
  const StringRef name = callee->getName();
  if (name == "_Znwm" || name == "_Znam")
  {
    if (!allBits(arguments, 1) || arguments[0].d_bits.getZExtValue() > maxAllocation)
    {
      return fail("a very large allocation");
    }
    result = RuntimeValue::fromAddress({addBlock(MemoryBlock::Kind::Heap, arguments[0].d_bits.getZExtValue()), 0});
    return true;
  }
  if (name == "_ZdlPv" || name == "_ZdlPvm" || name == "_ZdaPv" || name == "_ZdaPvm")
  {
    if (!arguments[0].isAddress())
    {
      return fail("a bad delete");
    }
    const MemoryAddress deleted = arguments[0].d_address;
    if (deleted.isNull())
    {
      return true;
    }
    MemoryBlock &block = d_memory[deleted.d_block];
    if (block.d_kind != MemoryBlock::Kind::Heap || block.d_isFreed || deleted.d_offset)
    {
      return fail("a bad delete");
    }
    block.d_isFreed = true;
    return true;
  }
  if (name == "__cxa_atexit")
  {
    if (!arguments[0].isAddress() || !arguments[1].isAddress() ||
        d_memory[arguments[0].d_address.d_block].d_kind != MemoryBlock::Kind::Function)
    {
      return fail("an unusual exit handler");
    }
    d_exitHandlers.push_back(
        {cast<Function>(d_memory[arguments[0].d_address.d_block].d_global), arguments[1].d_address});
    result = RuntimeValue::fromBits(APInt(32, 0));
    return true;
  }
  if (name == "_ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_")
  {
    if (!allBits(arguments, 1) || !arguments[1].isAddress() || !arguments[2].isAddress() || !arguments[3].isAddress())
    {
      return fail("a malformed tree");
    }
    return insertTreeNode(!arguments[0].d_bits.isZero(), arguments[1].d_address, arguments[2].d_address,
                          arguments[3].d_address);
  }
  if (name.starts_with("_ZSt18_Rb_tree_decrement") || name.starts_with("_ZSt18_Rb_tree_increment"))
  {
    return arguments[0].isAddress() ? stepTreeIterator(arguments[0].d_address, name.contains("increment"), result)
                                    : fail("a malformed tree");
  }
#ifdef __GLIBCXX__
  if (name == "_ZNKSt8__detail20_Prime_rehash_policy11_M_next_bktEm" ||
      name == "_ZNKSt8__detail20_Prime_rehash_policy14_M_need_rehashEmmm")
  {
    return callHashTablePolicy(arguments, result);
  }
#endif
  if (name == "_ZSt11_Hash_bytesPKvmm" || name == "memcmp" || name == "bcmp" || name == "strlen" || name == "memchr")
  {
    return callByteFunction(name, arguments, result);
  }
  if (callee->isDeclaration())
  {
    return fail("a call to " + name + ", whose code is not visible");
  }
  return execute(callee, arguments, result);
}

bool IrInterpreter::call(CallBase &call, std::vector<RuntimeValue> &arguments, RuntimeValue &result)
{
  Function *callee = call.getCalledFunction();
  if (!callee)
  {
    return fail("an indirect call");
  }
  for (unsigned index = 0; index < arguments.size(); index++)
  {
    if (arguments[index].isPoison() && call.isPassingUndefUB(index))
    {
      return fail("an uninitialised argument");
    }
  }
  if (auto *memoryCall = dyn_cast<MemIntrinsic>(&call))
  {
    return callMemoryIntrinsic(*memoryCall, arguments);
  }
  if (callee->getIntrinsicID() != Intrinsic::not_intrinsic)
  {
    return callIntrinsic(callee, arguments, result);
  }
  return callByName(callee, arguments, result);
}

// --- execution --------------------------------------------------------------

std::optional<RuntimeValue> IrInterpreter::run(Function *function, std::vector<RuntimeValue> arguments)
{
  RuntimeValue result;
  if (!d_failureReason.empty() || !execute(function, arguments, result))
  {
    return std::nullopt;
  }
  return result;
}

bool IrInterpreter::evaluateConstant(Constant *constant, RuntimeValue &result)
{
  if (auto *integer = dyn_cast<ConstantInt>(constant))
  {
    result = RuntimeValue::fromBits(integer->getValue());
    return true;
  }
  if (auto *constantFloat = dyn_cast<ConstantFP>(constant))
  {
    result = RuntimeValue::fromBits(constantFloat->getValueAPF().bitcastToAPInt());
    return true;
  }
  if (isa<ConstantPointerNull>(constant))
  {
    result = RuntimeValue::fromAddress({});
    return true;
  }
  if (isa<UndefValue>(constant))
  {
    result = RuntimeValue();
    return true;
  }
  if (constant->getType()->isPointerTy())
  {
    APInt offset(64, 0);
    auto *base = constant->stripAndAccumulateConstantOffsets(d_dataLayout, offset, true);
    if (auto *global = dyn_cast<GlobalValue>(base))
    {
      result = RuntimeValue::fromAddress({blockFor(global), offset.getSExtValue()});
      return true;
    }
  }
  if (constant->getType()->isAggregateType())
  {
    std::vector<RuntimeValue> elements;
    for (unsigned index = 0; auto *element = constant->getAggregateElement(index); index++)
    {
      if (!evaluateConstant(element, elements.emplace_back()))
      {
        return false;
      }
    }
    result = RuntimeValue::fromElements(std::move(elements));
    return true;
  }
  return fail("a constant it cannot evaluate");
}

bool IrInterpreter::evaluateOperand(const ValueMap &values, Value *operand, RuntimeValue &result)
{
  if (auto *constantOperand = dyn_cast<Constant>(operand))
  {
    return evaluateConstant(constantOperand, result);
  }
  auto found = values.find(operand);
  if (found == values.end())
  {
    return fail("an unsupported value");
  }
  result = found->second;
  return true;
}

bool IrInterpreter::evaluateAddress(GEPOperator &address, const ValueMap &values, RuntimeValue &result)
{
  SmallMapVector<Value *, APInt, 4> variableOffsets;
  APInt offset(64, 0);
  RuntimeValue base;
  if (!address.getType()->isPointerTy() || !address.collectOffset(d_dataLayout, 64, variableOffsets, offset) ||
      !evaluateOperand(values, address.getPointerOperand(), base))
  {
    return fail("unsupported address arithmetic");
  }
  for (auto &[variable, scale] : variableOffsets)
  {
    RuntimeValue index;
    if (!evaluateOperand(values, variable, index))
    {
      return false;
    }
    if (!index.isBits())
    {
      return fail("unsupported address arithmetic");
    }
    offset += index.d_bits.sextOrTrunc(64) * scale;
  }
  if (address.hasNoUnsignedWrap() && offset.isNegative())
  {
    return fail("unsupported address arithmetic");
  }
  if (!base.isAddress())
  {
    return true;
  }
  const MemoryAddress moved = base.d_address.advancedBy(offset.getSExtValue());
  // An out-of-range address may be undefined behaviour; do not guess.
  bool isOutOfRange = moved.isNull() ? moved.d_offset != 0
                                     : moved.d_offset < 0 || uint64_t(moved.d_offset) > d_memory[moved.d_block].size();
  if (isOutOfRange)
  {
    return fail("an out-of-range address");
  }
  result = RuntimeValue::fromAddress(moved);
  return true;
}

bool IrInterpreter::evaluateAggregate(Instruction &inst, const ValueMap &values, RuntimeValue &result)
{
  auto *extract = dyn_cast<ExtractValueInst>(&inst);
  ArrayRef<unsigned> indices = extract ? extract->getIndices() : cast<InsertValueInst>(inst).getIndices();
  RuntimeValue aggregate;
  if (indices.size() != 1 || !evaluateOperand(values, inst.getOperand(0), aggregate))
  {
    return fail("a nested aggregate");
  }
  if (aggregate.isPoison())
  {
    auto *structType = dyn_cast<StructType>(inst.getOperand(0)->getType());
    if (!structType)
    {
      return fail("a nested aggregate");
    }
    aggregate = RuntimeValue::fromElements(std::vector<RuntimeValue>(structType->getNumElements()));
  }
  RuntimeValue &element = aggregate.d_elements[indices[0]];
  if (extract)
  {
    result = element;
    return true;
  }
  if (!evaluateOperand(values, inst.getOperand(1), element))
  {
    return false;
  }
  result = aggregate;
  return true;
}

bool IrInterpreter::evaluateComparison(ICmpInst &compare, const RuntimeValue &left, const RuntimeValue &right,
                                       RuntimeValue &result)
{
  if (left.isBits() && right.isBits())
  {
    if (compare.hasSameSign() && left.d_bits.isNegative() != right.d_bits.isNegative())
    {
      return true; // poison
    }
    result = RuntimeValue::fromBits(APInt(1, ICmpInst::compare(left.d_bits, right.d_bits, compare.getPredicate())));
    return true;
  }
  if (left.isAddress() && right.isAddress())
  {
    const MemoryAddress first = left.d_address, second = right.d_address;
    if (first.d_block == second.d_block)
    {
      bool holds = ICmpInst::compare(APInt(64, first.d_offset, true), APInt(64, second.d_offset, true),
                                     compare.getUnsignedPredicate());
      result = RuntimeValue::fromBits(APInt(1, holds));
      return true;
    }
    // Different objects differ, except that one-past-the-end is unknown.
    auto isInsideObject = [&](MemoryAddress address) {
      const MemoryBlock &block = d_memory[address.d_block];
      return (address.d_offset >= 0 && uint64_t(address.d_offset) < block.size()) ||
             block.d_kind == MemoryBlock::Kind::Function;
    };
    bool knownToDiffer = first.isNull() || second.isNull() || (isInsideObject(first) && isInsideObject(second));
    if (!compare.isEquality() || !knownToDiffer)
    {
      return fail("a comparison of unrelated addresses");
    }
    result = RuntimeValue::fromBits(APInt(1, compare.getPredicate() == ICmpInst::ICMP_NE));
    return true;
  }
  if (!left.isPoison() && !right.isPoison())
  {
    return fail("a comparison of an address and a number");
  }
  return true;
}

bool IrInterpreter::evaluateFloatArithmetic(BinaryOperator &binary, const APInt &left, const APInt &right,
                                            RuntimeValue &result)
{
  if (binary.getFastMathFlags().any())
  {
    return fail("fast-math floating point");
  }
  const fltSemantics &semantics = binary.getType()->getFltSemantics();
  const auto rounding = APFloat::rmNearestTiesToEven;
  APFloat computed(semantics, left);
  const APFloat operand(semantics, right);
  switch (binary.getOpcode())
  {
  case Instruction::FAdd: computed.add(operand, rounding); break;
  case Instruction::FSub: computed.subtract(operand, rounding); break;
  case Instruction::FMul: computed.multiply(operand, rounding); break;
  case Instruction::FDiv: computed.divide(operand, rounding); break;
  default: return fail("unsupported floating point");
  }
  if (computed.isNaN())
  {
    return fail("a NaN result");
  }
  result = RuntimeValue::fromBits(computed.bitcastToAPInt());
  return true;
}

bool IrInterpreter::evaluateIntegerArithmetic(BinaryOperator &binary, const APInt &left, const APInt &right,
                                              RuntimeValue &result)
{
  const unsigned width = left.getBitWidth();
  bool noSignedWrap = false, noUnsignedWrap = false, isExact = false;
  if (auto *overflowing = dyn_cast<OverflowingBinaryOperator>(&binary))
  {
    noSignedWrap = overflowing->hasNoSignedWrap();
    noUnsignedWrap = overflowing->hasNoUnsignedWrap();
  }
  if (auto *possiblyExact = dyn_cast<PossiblyExactOperator>(&binary))
  {
    isExact = possiblyExact->isExact();
  }
  bool signedOverflow = false, unsignedOverflow = false, isPoison = false;
  APInt computed(width, 0);
  const auto opcode = binary.getOpcode();
  switch (opcode)
  {
  case Instruction::Add:
    computed = left.sadd_ov(right, signedOverflow);
    (void)left.uadd_ov(right, unsignedOverflow);
    break;
  case Instruction::Sub:
    computed = left.ssub_ov(right, signedOverflow);
    (void)left.usub_ov(right, unsignedOverflow);
    break;
  case Instruction::Mul:
    computed = left.smul_ov(right, signedOverflow);
    (void)left.umul_ov(right, unsignedOverflow);
    break;
  case Instruction::And: computed = left & right; break;
  case Instruction::Or:
    computed = left | right;
    isPoison = cast<PossiblyDisjointInst>(binary).isDisjoint() && left.intersects(right);
    break;
  case Instruction::Xor: computed = left ^ right; break;
  case Instruction::Shl:
    isPoison = right.uge(width);
    if (isPoison)
    {
      break;
    }
    computed = left.sshl_ov(right, signedOverflow);
    (void)left.ushl_ov(right, unsignedOverflow);
    break;
  case Instruction::LShr:
  case Instruction::AShr:
    isPoison = right.uge(width);
    if (isPoison)
    {
      break;
    }
    computed = opcode == Instruction::LShr ? left.lshr(right) : left.ashr(right);
    isPoison = isExact && computed.shl(right) != left;
    break;
  case Instruction::UDiv:
  case Instruction::URem:
  case Instruction::SDiv:
  case Instruction::SRem: {
    bool isSigned = opcode == Instruction::SDiv || opcode == Instruction::SRem;
    if (right.isZero() || (isSigned && left.isMinSignedValue() && right.isAllOnes()))
    {
      return fail("an undefined division");
    }
    computed = opcode == Instruction::UDiv   ? left.udiv(right)
               : opcode == Instruction::URem ? left.urem(right)
               : opcode == Instruction::SDiv ? left.sdiv(right)
                                             : left.srem(right);
    isPoison = isExact && computed * right != left;
    break;
  }
  default: return fail("an unsupported operation");
  }
  isPoison |= (noSignedWrap && signedOverflow) || (noUnsignedWrap && unsignedOverflow);
  if (!isPoison)
  {
    result = RuntimeValue::fromBits(computed);
  }
  return true;
}

bool IrInterpreter::evaluateBinary(BinaryOperator &binary, const RuntimeValue &left, const RuntimeValue &right,
                                   RuntimeValue &result)
{
  if (left.isAddress() || right.isAddress())
  {
    bool isDistance = binary.getOpcode() == Instruction::Sub && left.isAddress() && right.isAddress() &&
                      left.d_address.d_block == right.d_address.d_block;
    if (!isDistance)
    {
      return fail("arithmetic on an address");
    }
    result = RuntimeValue::fromBits(APInt(64, left.d_address.d_offset - right.d_address.d_offset, true));
    return true;
  }
  if (left.isBits() && right.isBits())
  {
    Type *type = binary.getType();
    if (type->isFloatTy() || type->isDoubleTy())
    {
      return evaluateFloatArithmetic(binary, left.d_bits, right.d_bits, result);
    }
    if (type->isIntegerTy())
    {
      return evaluateIntegerArithmetic(binary, left.d_bits, right.d_bits, result);
    }
    return fail("a vector operation");
  }
  if (binary.isIntDivRem())
  {
    return fail("an undefined division");
  }
  return true;
}

bool IrInterpreter::evaluateCast(CastInst &castInst, const RuntimeValue &operand, RuntimeValue &result)
{
  Type *source = castInst.getSrcTy(), *target = castInst.getDestTy();
  if (target->isVectorTy() || source->isVectorTy())
  {
    return fail("a vector operation");
  }
  if (operand.isAddress())
  {
    if (!isa<PtrToIntInst>(castInst) && !isa<IntToPtrInst>(castInst))
    {
      return fail("arithmetic on an address");
    }
    if (d_dataLayout.getTypeSizeInBits(target) != 64)
    {
      return fail("arithmetic on an address");
    }
    result = operand;
    return true;
  }
  if (!operand.isBits())
  {
    return true;
  }
  const APInt &bits = operand.d_bits;
  const unsigned targetWidth = target->getPrimitiveSizeInBits();
  switch (castInst.getOpcode())
  {
  case Instruction::Trunc: {
    auto &truncate = cast<TruncInst>(castInst);
    APInt truncated = bits.trunc(targetWidth);
    bool isPoison = (truncate.hasNoUnsignedWrap() && truncated.zext(bits.getBitWidth()) != bits) ||
                    (truncate.hasNoSignedWrap() && truncated.sext(bits.getBitWidth()) != bits);
    if (!isPoison)
    {
      result = RuntimeValue::fromBits(truncated);
    }
    return true;
  }
  case Instruction::ZExt:
    if (!(castInst.hasNonNeg() && bits.isNegative()))
    {
      result = RuntimeValue::fromBits(bits.zext(targetWidth));
    }
    return true;
  case Instruction::SExt: result = RuntimeValue::fromBits(bits.sext(targetWidth)); return true;
  case Instruction::BitCast: result = operand; return true;
  case Instruction::SIToFP:
  case Instruction::UIToFP: {
    if (!target->isFloatTy() && !target->isDoubleTy())
    {
      return fail("unsupported floating point");
    }
    if (isa<UIToFPInst>(castInst) && castInst.hasNonNeg() && bits.isNegative())
    {
      return fail("unsupported floating point");
    }
    APFloat converted(target->getFltSemantics());
    converted.convertFromAPInt(bits, isa<SIToFPInst>(castInst), APFloat::rmNearestTiesToEven);
    result = RuntimeValue::fromBits(converted.bitcastToAPInt());
    return true;
  }
  case Instruction::FPToSI:
  case Instruction::FPToUI: {
    APSInt converted(targetWidth, isa<FPToUIInst>(castInst));
    bool isExact = false;
    auto status = APFloat(source->getFltSemantics(), bits).convertToInteger(converted, APFloat::rmTowardZero, &isExact);
    if (status & APFloat::opInvalidOp)
    {
      return fail("an out-of-range conversion");
    }
    result = RuntimeValue::fromBits(converted);
    return true;
  }
  case Instruction::FPExt:
  case Instruction::FPTrunc: {
    APFloat converted(source->getFltSemantics(), bits);
    bool losesInformation = false;
    if (castInst.getFastMathFlags().any() || converted.isNaN())
    {
      return fail("unsupported floating point");
    }
    converted.convert(target->getFltSemantics(), APFloat::rmNearestTiesToEven, &losesInformation);
    result = RuntimeValue::fromBits(converted.bitcastToAPInt());
    return true;
  }
  case Instruction::IntToPtr:
    if (!bits.isZero())
    {
      return fail("an integer used as a pointer");
    }
    result = RuntimeValue::fromAddress({});
    return true;
  default: return fail("an unsupported conversion");
  }
}

// Everything except calls, local variables and control flow.
bool IrInterpreter::evaluateInstruction(Instruction &inst, const ValueMap &values, RuntimeValue &result)
{
  if (auto *loadInst = dyn_cast<LoadInst>(&inst))
  {
    RuntimeValue address;
    if (!loadInst->isSimple())
    {
      return fail("a volatile or atomic access");
    }
    if (!evaluateOperand(values, loadInst->getPointerOperand(), address))
    {
      return false;
    }
    return (address.isAddress() && load(address.d_address, inst.getType(), result)) || fail("a bad load");
  }
  if (auto *storeInst = dyn_cast<StoreInst>(&inst))
  {
    RuntimeValue address, stored;
    if (!storeInst->isSimple())
    {
      return fail("a volatile or atomic access");
    }
    if (!evaluateOperand(values, storeInst->getPointerOperand(), address) ||
        !evaluateOperand(values, storeInst->getValueOperand(), stored))
    {
      return false;
    }
    return (address.isAddress() && store(address.d_address, storeInst->getValueOperand()->getType(), stored)) ||
           fail("a bad store");
  }
  if (auto *address = dyn_cast<GEPOperator>(&inst))
  {
    return evaluateAddress(*address, values, result);
  }
  if (isa<ExtractValueInst>(inst) || isa<InsertValueInst>(inst))
  {
    return evaluateAggregate(inst, values, result);
  }
  if (auto *select = dyn_cast<SelectInst>(&inst))
  {
    RuntimeValue condition;
    if (!evaluateOperand(values, select->getCondition(), condition))
    {
      return false;
    }
    if (!condition.isBits() || condition.d_bits.getBitWidth() != 1)
    {
      return fail("a decision on uninitialised data");
    }
    return evaluateOperand(values, condition.d_bits.isZero() ? select->getFalseValue() : select->getTrueValue(),
                           result);
  }
  if (auto *cast = dyn_cast<CastInst>(&inst))
  {
    RuntimeValue operand;
    return evaluateOperand(values, inst.getOperand(0), operand) && evaluateCast(*cast, operand, result);
  }
  if (isa<FreezeInst>(inst))
  {
    if (!evaluateOperand(values, inst.getOperand(0), result))
    {
      return false;
    }
    return !result.isPoison() || fail("uninitialised data");
  }
  if (!isa<CmpInst>(inst) && !isa<BinaryOperator>(inst))
  {
    return fail(Twine("an unsupported operation (") + inst.getOpcodeName() + ")");
  }
  RuntimeValue left, right;
  if (!evaluateOperand(values, inst.getOperand(0), left) || !evaluateOperand(values, inst.getOperand(1), right))
  {
    return false;
  }
  if (auto *compare = dyn_cast<ICmpInst>(&inst))
  {
    return evaluateComparison(*compare, left, right, result);
  }
  if (auto *binary = dyn_cast<BinaryOperator>(&inst))
  {
    return evaluateBinary(*binary, left, right, result);
  }
  auto &floatCompare = cast<FCmpInst>(inst);
  Type *operandType = inst.getOperand(0)->getType();
  if (!left.isBits() || !right.isBits() || floatCompare.getFastMathFlags().any() || operandType->isVectorTy())
  {
    return fail("unsupported floating point");
  }
  const fltSemantics &semantics = operandType->getFltSemantics();
  bool holds =
      FCmpInst::compare(APFloat(semantics, left.d_bits), APFloat(semantics, right.d_bits), floatCompare.getPredicate());
  result = RuntimeValue::fromBits(APInt(1, holds));
  return true;
}

bool IrInterpreter::execute(Function *function, const std::vector<RuntimeValue> &arguments, RuntimeValue &result)
{
  const int maxCallDepth = 200;
  if (++d_callDepth > maxCallDepth)
  {
    return fail("very deep recursion");
  }
  if (arguments.size() != function->arg_size())
  {
    return fail("a call with a mismatched signature");
  }
  ValueMap values;
  for (unsigned index = 0; index < arguments.size(); index++)
  {
    values[function->getArg(index)] = arguments[index];
  }
  std::vector<int> stackBlocks;
  BasicBlock *current = &function->getEntryBlock(), *previous = nullptr;
  while (true)
  {
    BasicBlock *next = nullptr;
    std::vector<std::pair<PHINode *, RuntimeValue>> phiValues; // all are read before any is written
    for (PHINode &phi : current->phis())
    {
      RuntimeValue incoming;
      if (!evaluateOperand(values, phi.getIncomingValueForBlock(previous), incoming))
      {
        return false;
      }
      phiValues.push_back({&phi, incoming});
    }
    for (auto &[phi, incoming] : phiValues)
    {
      values[phi] = incoming;
    }
    for (Instruction &inst : *current)
    {
      if (isa<PHINode>(inst))
      {
        continue;
      }
      if (++d_executedSteps > d_maxSteps)
      {
        return fail("it takes too long to evaluate");
      }
      RuntimeValue computed;
      if (auto *returnInst = dyn_cast<ReturnInst>(&inst))
      {
        if (returnInst->getReturnValue() && !evaluateOperand(values, returnInst->getReturnValue(), result))
        {
          return false;
        }
        for (int index : stackBlocks)
        {
          d_memory[index].d_isFreed = true;
        }
        d_callDepth--;
        return true;
      }
      if (auto *branch = dyn_cast<BranchInst>(&inst))
      {
        if (branch->isConditional())
        {
          if (!evaluateOperand(values, branch->getCondition(), computed))
          {
            return false;
          }
          if (!computed.isBits())
          {
            return fail("a decision on uninitialised data");
          }
        }
        next = branch->getSuccessor(branch->isConditional() && computed.d_bits.isZero());
      }
      else if (auto *switchInst = dyn_cast<SwitchInst>(&inst))
      {
        if (!evaluateOperand(values, switchInst->getCondition(), computed))
        {
          return false;
        }
        if (!computed.isBits())
        {
          return fail("a decision on uninitialised data");
        }
        auto *caseValue = ConstantInt::get(d_module.getContext(), computed.d_bits);
        next = switchInst->findCaseValue(caseValue)->getCaseSuccessor();
      }
      else if (auto *local = dyn_cast<AllocaInst>(&inst))
      {
        auto size = local->getAllocationSize(d_dataLayout);
        if (!size || size->isScalable())
        {
          return fail("a variable-size local array");
        }
        stackBlocks.push_back(addBlock(MemoryBlock::Kind::Stack, *size));
        computed = RuntimeValue::fromAddress({stackBlocks.back(), 0});
      }
      else if (auto *callInst = dyn_cast<CallBase>(&inst))
      {
        if (isa<DbgInfoIntrinsic>(callInst))
        {
          continue;
        }
        std::vector<RuntimeValue> callArguments;
        for (Value *argument : callInst->args())
        {
          callArguments.emplace_back();
          if (argument->getType()->isMetadataTy())
          {
            continue;
          }
          if (!evaluateOperand(values, argument, callArguments.back()))
          {
            return false;
          }
        }
        if (callInst->isInlineAsm())
        {
          return fail("inline assembly");
        }
        if (!call(*callInst, callArguments, computed))
        {
          return false;
        }
        if (auto *invoke = dyn_cast<InvokeInst>(callInst))
        {
          next = invoke->getNormalDest();
        }
      }
      else if (!evaluateInstruction(inst, values, computed))
      {
        return false;
      }
      if (!inst.getType()->isVoidTy())
      {
        values[&inst] = computed;
      }
    }
    if (!next)
    {
      return fail("an exception or unreachable code");
    }
    previous = current;
    current = next;
  }
}

} // namespace airec
