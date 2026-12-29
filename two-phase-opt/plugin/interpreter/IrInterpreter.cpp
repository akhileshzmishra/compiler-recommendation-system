#include <llvm/ADT/APSInt.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IntrinsicInst.h>
#include <two-phase-opt/plugin/interpreter/IrInterpreter.h>
#include <unordered_map> // for std::__detail::_Prime_rehash_policy
using namespace llvm;

namespace airec {

IrInterpreter::IrInterpreter(Module &Module, uint64_t MaxSteps)
    : d_module(Module), d_dataLayout(Module.getDataLayout()), d_maxSteps(MaxSteps)
{
  addBlock(MemoryBlock::Kind::Null, 0);
}

bool IrInterpreter::fail(const Twine &Reason)
{
  if (d_failureReason.empty())
  {
    d_failureReason = Reason.str();
  }
  return false;
}

// --- memory -----------------------------------------------------------------

int IrInterpreter::addBlock(MemoryBlock::Kind Kind, uint64_t Size)
{
  MemoryBlock &Added = d_memory.emplace_back();
  Added.d_kind = Kind;
  Added.d_bytes.resize(Size);
  Added.d_isInitialized.assign(Size, 0);
  return int(d_memory.size()) - 1;
}

int IrInterpreter::blockFor(GlobalValue *Global)
{
  auto Found = d_blockOfGlobal.find(Global);
  if (Found != d_blockOfGlobal.end())
  {
    return Found->second;
  }
  auto *Variable = dyn_cast<GlobalVariable>(Global);
  uint64_t Size = Variable && Variable->getValueType()->isSized()
                      ? uint64_t(d_dataLayout.getTypeAllocSize(Variable->getValueType()))
                      : 0;
  int Index = addBlock(Variable ? MemoryBlock::Kind::Global : MemoryBlock::Kind::Function, Size);
  d_blockOfGlobal[Global] = Index;
  d_memory[Index].d_global = Global;
  // Only truly constant data may be read; other globals can change at run time.
  if (Variable && Variable->getValueType()->isSized() && Variable->isConstant() &&
      Variable->hasDefinitiveInitializer() && !writeConstant({Index, 0}, Variable->getInitializer()))
  {
    d_memory[Index].d_isInitialized.assign(Size, 0);
  }
  return Index;
}

int IrInterpreter::allowWrites(GlobalVariable *Global)
{
  int Index = blockFor(Global);
  if (!Global->hasDefinitiveInitializer() || !writeConstant({Index, 0}, Global->getInitializer()))
  {
    fail("its starting value is unknown");
  }
  d_memory[Index].d_isWritable = true;
  return Index;
}

bool IrInterpreter::writeConstant(MemoryAddress Address, Constant *Constant)
{
  Type *Type = Constant->getType();
  if (isa<UndefValue>(Constant))
  {
    return true;
  }
  if (Constant->isNullValue())
  {
    auto &IsInitialized = d_memory[Address.d_block].d_isInitialized;
    std::fill_n(IsInitialized.begin() + Address.d_offset, uint64_t(d_dataLayout.getTypeStoreSize(Type)), 1);
    return true;
  }
  if (auto *Struct = dyn_cast<StructType>(Type))
  {
    const StructLayout *Layout = d_dataLayout.getStructLayout(Struct);
    for (unsigned Index = 0; Index < Struct->getNumElements(); Index++)
    {
      if (!writeConstant(Address.advancedBy(Layout->getElementOffset(Index)), Constant->getAggregateElement(Index)))
      {
        return false;
      }
    }
    return true;
  }
  if (auto *Array = dyn_cast<ArrayType>(Type))
  {
    uint64_t ElementSize = d_dataLayout.getTypeAllocSize(Array->getElementType());
    for (unsigned Index = 0; Index < Array->getNumElements(); Index++)
    {
      if (!writeConstant(Address.advancedBy(Index * ElementSize), Constant->getAggregateElement(Index)))
      {
        return false;
      }
    }
    return true;
  }
  RuntimeValue Written;
  if (!evaluateConstant(Constant, Written))
  {
    return false;
  }
  bool WasWritable = d_memory[Address.d_block].d_isWritable;
  d_memory[Address.d_block].d_isWritable = true;
  bool Stored = store(Address, Type, Written);
  d_memory[Address.d_block].d_isWritable = WasWritable;
  return Stored;
}

bool IrInterpreter::checkAccess(MemoryAddress Address, uint64_t Size, bool IsWrite)
{
  const MemoryBlock &Block = d_memory[Address.d_block];
  if (Block.d_kind == MemoryBlock::Kind::Null || Block.d_kind == MemoryBlock::Kind::Function || Block.d_isFreed ||
      Address.d_offset < 0 || uint64_t(Address.d_offset) + Size > Block.size())
  {
    return fail("an invalid memory access");
  }
  if (IsWrite && Block.d_kind == MemoryBlock::Kind::Global && !Block.d_isWritable)
  {
    return fail("it writes to another global variable");
  }
  return true;
}

static bool isSupportedInMemory(Type *Type)
{
  return Type->isIntegerTy() || Type->isPointerTy() || Type->isFloatTy() || Type->isDoubleTy();
}

bool IrInterpreter::load(MemoryAddress Address, Type *Type, RuntimeValue &Result)
{
  if (!isSupportedInMemory(Type))
  {
    return fail("a load of an unsupported type");
  }
  const int64_t Size = uint64_t(d_dataLayout.getTypeStoreSize(Type));
  if (!checkAccess(Address, Size, false))
  {
    return false;
  }
  const MemoryBlock &Block = d_memory[Address.d_block];
  if (Block.d_kind == MemoryBlock::Kind::Global && !Block.d_isWritable)
  {
    auto *Global = cast<GlobalVariable>(Block.d_global);
    if (!Global->isConstant() || !Global->hasDefinitiveInitializer())
    {
      return fail("it reads a global variable that may change");
    }
  }
  auto Slot = Block.d_pointers.lower_bound(Address.d_offset - (MemoryBlock::PointerSize - 1));
  if (Slot != Block.d_pointers.end() && Slot->first < Address.d_offset + Size)
  {
    if (Slot->first != Address.d_offset || Size != MemoryBlock::PointerSize)
    {
      return fail("it reads part of a pointer");
    }
    Result = RuntimeValue::fromAddress(Slot->second);
    return true;
  }
  APInt Bits(Size * 8, 0);
  for (int64_t Index = 0; Index < Size; Index++)
  {
    if (!Block.d_isInitialized[Address.d_offset + Index])
    {
      Result = RuntimeValue();
      return true;
    }
    Bits.insertBits(APInt(8, Block.d_bytes[Address.d_offset + Index]), Index * 8);
  }
  if (Type->isPointerTy())
  {
    if (!Bits.isZero())
    {
      return fail("an integer used as a pointer");
    }
    Result = RuntimeValue::fromAddress({});
    return true;
  }
  Result = RuntimeValue::fromBits(Type->isIntegerTy() ? Bits.trunc(Type->getIntegerBitWidth()) : Bits);
  return true;
}

bool IrInterpreter::store(MemoryAddress Address, Type *Type, const RuntimeValue &Stored)
{
  if (!isSupportedInMemory(Type))
  {
    return fail("a store of an unsupported type");
  }
  const int64_t Size = uint64_t(d_dataLayout.getTypeStoreSize(Type));
  if (!checkAccess(Address, Size, true))
  {
    return false;
  }
  MemoryBlock &Block = d_memory[Address.d_block];
  const int64_t End = Address.d_offset + Size;
  auto Slot = Block.d_pointers.lower_bound(Address.d_offset - (MemoryBlock::PointerSize - 1));
  while (Slot != Block.d_pointers.end() && Slot->first < End)
  {
    if (Slot->first < Address.d_offset || Slot->first + MemoryBlock::PointerSize > End)
    {
      return fail("it overwrites part of a pointer");
    }
    Slot = Block.d_pointers.erase(Slot);
  }
  if (Stored.isAddress() && !Stored.d_address.isNull())
  {
    if (Size != MemoryBlock::PointerSize)
    {
      return fail("it stores part of a pointer");
    }
    Block.d_pointers[Address.d_offset] = Stored.d_address;
  }
  if (Stored.isAddress() && Stored.d_address.isNull() && Stored.d_address.d_offset)
  {
    return fail("an integer used as a pointer");
  }
  APInt Bits = Stored.isBits() ? Stored.d_bits.zext(std::max<unsigned>(Size * 8, Stored.d_bits.getBitWidth()))
                               : APInt(Size * 8, 0);
  for (int64_t Index = 0; Index < Size; Index++)
  {
    Block.d_bytes[Address.d_offset + Index] = Bits.extractBitsAsZExtValue(8, Index * 8);
    Block.d_isInitialized[Address.d_offset + Index] = !Stored.isPoison();
  }
  return true;
}

bool IrInterpreter::copyMemory(MemoryAddress Target, MemoryAddress Source, uint64_t Size)
{
  if (!Size)
  {
    return true;
  }
  if (!checkAccess(Source, Size, false) || !checkAccess(Target, Size, true))
  {
    return false;
  }
  const MemoryBlock &SourceBlock = d_memory[Source.d_block];
  if (SourceBlock.d_kind == MemoryBlock::Kind::Global && !SourceBlock.d_isWritable &&
      !cast<GlobalVariable>(SourceBlock.d_global)->isConstant())
  {
    return fail("it reads a global variable that may change");
  }
  // Does either end of the range fall inside a pointer?
  auto cutsPointer = [&](MemoryAddress Start) {
    const auto &Pointers = d_memory[Start.d_block].d_pointers;
    const int64_t End = Start.d_offset + int64_t(Size), Overlap = MemoryBlock::PointerSize - 1;
    auto CutAtEnd = Pointers.lower_bound(End - Overlap);
    return Pointers.lower_bound(Start.d_offset - Overlap) != Pointers.lower_bound(Start.d_offset) ||
           (CutAtEnd != Pointers.end() && CutAtEnd->first < End);
  };
  if (cutsPointer(Source) || cutsPointer(Target))
  {
    return fail("it copies part of a pointer");
  }
  // Copied out first, because the two ranges may overlap.
  auto FirstByte = SourceBlock.d_bytes.begin() + Source.d_offset;
  auto FirstFlag = SourceBlock.d_isInitialized.begin() + Source.d_offset;
  std::vector<uint8_t> Bytes(FirstByte, FirstByte + Size);
  std::vector<char> IsInitialized(FirstFlag, FirstFlag + Size);
  std::vector<std::pair<int64_t, MemoryAddress>> Pointers;
  for (auto Slot = SourceBlock.d_pointers.lower_bound(Source.d_offset);
       Slot != SourceBlock.d_pointers.end() && Slot->first < Source.d_offset + int64_t(Size); ++Slot)
  {
    Pointers.push_back({Slot->first - Source.d_offset, Slot->second});
  }
  MemoryBlock &TargetBlock = d_memory[Target.d_block];
  TargetBlock.d_pointers.erase(TargetBlock.d_pointers.lower_bound(Target.d_offset),
                               TargetBlock.d_pointers.lower_bound(Target.d_offset + int64_t(Size)));
  std::copy(Bytes.begin(), Bytes.end(), TargetBlock.d_bytes.begin() + Target.d_offset);
  std::copy(IsInitialized.begin(), IsInitialized.end(), TargetBlock.d_isInitialized.begin() + Target.d_offset);
  for (auto &[Offset, Pointer] : Pointers)
  {
    TargetBlock.d_pointers[Target.d_offset + Offset] = Pointer;
  }
  return true;
}

bool IrInterpreter::readBytes(MemoryAddress Address, uint64_t Size, std::string &Bytes)
{
  for (uint64_t Index = 0; Index < Size; Index++)
  {
    RuntimeValue Byte;
    if (!load(Address.advancedBy(Index), Type::getInt8Ty(d_module.getContext()), Byte))
    {
      return false;
    }
    if (!Byte.isBits())
    {
      return fail("uninitialised data");
    }
    Bytes.push_back(Byte.d_bits.getZExtValue());
  }
  return true;
}

// --- calls ------------------------------------------------------------------

namespace {

// Node layout in libstdc++'s red-black tree. The colour is at offset 0.
enum TreeField { ParentField = 8, LeftField = 16, RightField = 24 };

enum TreeColour { Red = 0, Black = 1 };

bool allBits(const std::vector<RuntimeValue> &Arguments, unsigned Count)
{
  return std::all_of(Arguments.begin(), Arguments.begin() + Count,
                     [](const RuntimeValue &Argument) { return Argument.isBits(); });
}

} // namespace

// libstdc++'s tree insertion lives in its shared library, so it is modelled here.
bool IrInterpreter::insertTreeNode(bool InsertLeft, MemoryAddress Node, MemoryAddress Parent, MemoryAddress Header)
{
  Type *PointerType = PointerType::getUnqual(d_module.getContext());
  Type *ColourType = Type::getInt32Ty(d_module.getContext());
  bool IsValid = true;
  auto getField = [&](MemoryAddress Owner, int Field) {
    RuntimeValue Loaded;
    IsValid = IsValid && load(Owner.advancedBy(Field), PointerType, Loaded) && Loaded.isAddress();
    return Loaded.d_address;
  };
  auto setField = [&](MemoryAddress Owner, int Field, MemoryAddress Target) {
    IsValid = IsValid && store(Owner.advancedBy(Field), PointerType, RuntimeValue::fromAddress(Target));
  };
  auto getColour = [&](MemoryAddress Owner) -> uint64_t {
    RuntimeValue Loaded;
    IsValid = IsValid && load(Owner, ColourType, Loaded) && Loaded.isBits();
    return IsValid ? Loaded.d_bits.getZExtValue() : uint64_t(Black);
  };
  auto setColour = [&](MemoryAddress Owner, TreeColour Colour) {
    IsValid = IsValid && store(Owner, ColourType, RuntimeValue::fromBits(APInt(32, Colour)));
  };
  setField(Node, ParentField, Parent);
  setField(Node, LeftField, {});
  setField(Node, RightField, {});
  setColour(Node, Red);
  if (InsertLeft)
  {
    setField(Parent, LeftField, Node);
    if (Parent == Header)
    {
      setField(Header, ParentField, Node);
      setField(Header, RightField, Node);
    }
    else if (Parent == getField(Header, LeftField))
    {
      setField(Header, LeftField, Node);
    }
  }
  else
  {
    setField(Parent, RightField, Node);
    if (Parent == getField(Header, RightField))
    {
      setField(Header, RightField, Node);
    }
  }
  // The child of Top on side ChildSide moves up and takes Top's place.
  auto rotate = [&](MemoryAddress Top, int ChildSide, int OtherSide) {
    MemoryAddress Child = getField(Top, ChildSide), Moved = getField(Child, OtherSide);
    setField(Top, ChildSide, Moved);
    if (!Moved.isNull())
    {
      setField(Moved, ParentField, Top);
    }
    MemoryAddress Above = getField(Top, ParentField);
    setField(Child, ParentField, Above);
    if (Top == getField(Header, ParentField))
    {
      setField(Header, ParentField, Child);
    }
    else if (Top == getField(Above, LeftField))
    {
      setField(Above, LeftField, Child);
    }
    else
    {
      setField(Above, RightField, Child);
    }
    setField(Child, OtherSide, Top);
    setField(Top, ParentField, Child);
  };
  while (IsValid && !(Node == getField(Header, ParentField)) && getColour(getField(Node, ParentField)) == Red)
  {
    MemoryAddress NodeParent = getField(Node, ParentField), Grandparent = getField(NodeParent, ParentField);
    int Side = NodeParent == getField(Grandparent, LeftField) ? LeftField : RightField;
    int OtherSide = Side == LeftField ? RightField : LeftField;
    MemoryAddress Uncle = getField(Grandparent, OtherSide);
    if (!Uncle.isNull() && getColour(Uncle) == Red)
    {
      setColour(NodeParent, Black);
      setColour(Uncle, Black);
      setColour(Grandparent, Red);
      Node = Grandparent;
    }
    else
    {
      if (Node == getField(NodeParent, OtherSide))
      {
        Node = NodeParent;
        rotate(Node, OtherSide, Side);
      }
      setColour(getField(Node, ParentField), Black);
      MemoryAddress Top = getField(getField(Node, ParentField), ParentField);
      setColour(Top, Red);
      rotate(Top, Side, OtherSide);
    }
  }
  if (IsValid)
  {
    setColour(getField(Header, ParentField), Black);
  }
  return IsValid || fail("a malformed tree");
}

bool IrInterpreter::stepTreeIterator(MemoryAddress Node, bool Forward, RuntimeValue &Result)
{
  Type *PointerType = PointerType::getUnqual(d_module.getContext());
  bool IsValid = true;
  auto getField = [&](MemoryAddress Owner, int Field) {
    RuntimeValue Loaded;
    IsValid = IsValid && load(Owner.advancedBy(Field), PointerType, Loaded) && Loaded.isAddress();
    return Loaded.d_address;
  };
  const int Side = Forward ? RightField : LeftField, OtherSide = Forward ? LeftField : RightField;
  if (!Forward)
  { // stepping back from the header gives the rightmost node
    RuntimeValue Colour;
    if (!load(Node, Type::getInt32Ty(d_module.getContext()), Colour) || !Colour.isBits())
    {
      return fail("a malformed tree");
    }
    if (Colour.d_bits == Red && getField(getField(Node, ParentField), ParentField) == Node)
    {
      Result = RuntimeValue::fromAddress(getField(Node, RightField));
      return IsValid;
    }
  }
  MemoryAddress Child = getField(Node, Side);
  if (!Child.isNull())
  {
    while (IsValid && !getField(Child, OtherSide).isNull())
    {
      Child = getField(Child, OtherSide);
    }
    Node = Child;
  }
  else
  {
    MemoryAddress Above = getField(Node, ParentField);
    while (IsValid && Node == getField(Above, Side))
    {
      Node = Above;
      Above = getField(Above, ParentField);
    }
    if (!Forward || !(getField(Node, RightField) == Above))
    {
      Node = Above;
    }
  }
  Result = RuntimeValue::fromAddress(Node);
  return IsValid || fail("a malformed tree");
}

bool IrInterpreter::callMemoryIntrinsic(MemIntrinsic &Call, const std::vector<RuntimeValue> &Arguments)
{
  const RuntimeValue &Target = Arguments[0], &Source = Arguments[1], &Length = Arguments[2];
  if (Call.isVolatile() || !Target.isAddress() || !Length.isBits())
  {
    return fail("an unsupported memory operation");
  }
  const uint64_t Size = Length.d_bits.getZExtValue();
  if (isa<MemTransferInst>(Call))
  {
    return Source.isAddress() ? copyMemory(Target.d_address, Source.d_address, Size) : fail("a bad copy");
  }
  if (!Size)
  {
    return true;
  }
  if (!checkAccess(Target.d_address, Size, true))
  {
    return false;
  }
  auto &Pointers = d_memory[Target.d_address.d_block].d_pointers; // whole pointers inside the range go first
  const int64_t End = Target.d_address.d_offset + int64_t(Size);
  for (auto Slot = Pointers.lower_bound(Target.d_address.d_offset);
       Slot != Pointers.end() && Slot->first + MemoryBlock::PointerSize <= End;)
  {
    Slot = Pointers.erase(Slot);
  }
  for (uint64_t Index = 0; Index < Size; Index++)
  {
    if (!store(Target.d_address.advancedBy(Index), Type::getInt8Ty(d_module.getContext()), Source))
    {
      return false;
    }
  }
  return true;
}

bool IrInterpreter::callIntrinsic(Function *Callee, const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result)
{
  const Intrinsic::ID Id = Callee->getIntrinsicID();
  switch (Id)
  {
  case Intrinsic::lifetime_start:
  case Intrinsic::lifetime_end:
  case Intrinsic::assume:
  case Intrinsic::dbg_value:
  case Intrinsic::dbg_declare:
  case Intrinsic::experimental_noalias_scope_decl:
  case Intrinsic::invariant_start:
  case Intrinsic::invariant_end: return true;
  case Intrinsic::expect: Result = Arguments[0]; return true;
  case Intrinsic::umax:
  case Intrinsic::umin:
  case Intrinsic::smax:
  case Intrinsic::smin: {
    if (!allBits(Arguments, 2))
    {
      return Arguments[0].isAddress() || Arguments[1].isAddress() ? fail("min or max of a pointer") : true;
    }
    const APInt &Left = Arguments[0].d_bits, &Right = Arguments[1].d_bits;
    bool TakeLeft = Id == Intrinsic::umax   ? Left.uge(Right)
                    : Id == Intrinsic::umin ? Left.ule(Right)
                    : Id == Intrinsic::smax ? Left.sge(Right)
                                            : Left.sle(Right);
    Result = TakeLeft ? Arguments[0] : Arguments[1];
    return true;
  }
  case Intrinsic::ctpop: {
    if (!allBits(Arguments, 1))
    {
      return fail("an unsupported intrinsic");
    }
    const APInt &Operand = Arguments[0].d_bits;
    Result = RuntimeValue::fromBits(APInt(Operand.getBitWidth(), Operand.popcount()));
    return true;
  }
  case Intrinsic::ctlz:
  case Intrinsic::cttz: {
    if (!allBits(Arguments, 1) || Arguments[0].d_bits.isZero())
    {
      return fail("an unsupported intrinsic");
    }
    const APInt &Operand = Arguments[0].d_bits;
    unsigned Zeros = Id == Intrinsic::ctlz ? Operand.countl_zero() : Operand.countr_zero();
    Result = RuntimeValue::fromBits(APInt(Operand.getBitWidth(), Zeros));
    return true;
  }
  case Intrinsic::abs:
    if (!allBits(Arguments, 1) || Arguments[0].d_bits.isMinSignedValue())
    {
      return fail("an unsupported intrinsic");
    }
    Result = RuntimeValue::fromBits(Arguments[0].d_bits.abs());
    return true;
  case Intrinsic::fshl:
  case Intrinsic::fshr: {
    if (!allBits(Arguments, 3))
    {
      return fail("an unsupported intrinsic");
    }
    const APInt &High = Arguments[0].d_bits, &Low = Arguments[1].d_bits;
    const unsigned Width = High.getBitWidth(), Amount = Arguments[2].d_bits.urem(Width);
    if (!Amount)
    {
      Result = Id == Intrinsic::fshl ? Arguments[0] : Arguments[1];
      return true;
    }
    const unsigned LeftShift = Id == Intrinsic::fshl ? Amount : Width - Amount;
    Result = RuntimeValue::fromBits(High.shl(LeftShift) | Low.lshr(Width - LeftShift));
    return true;
  }
  default: return fail("the intrinsic " + Callee->getName());
  }
}

bool IrInterpreter::callHashTablePolicy(const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result)
{
#ifdef __GLIBCXX__
  // The table sizes come from the same library the program will link against.
  Type *SizeType = Type::getInt64Ty(d_module.getContext());
  RuntimeValue MaxLoad, NextResize;
  if (!Arguments[0].isAddress())
  {
    return fail("a malformed hash table");
  }
  const MemoryAddress Policy = Arguments[0].d_address, NextResizeField = Policy.advancedBy(8);
  if (!load(Policy, Type::getFloatTy(d_module.getContext()), MaxLoad) || !MaxLoad.isBits() ||
      !load(NextResizeField, SizeType, NextResize) || !NextResize.isBits())
  {
    return fail("a malformed hash table");
  }
  std::__detail::_Prime_rehash_policy RehashPolicy(MaxLoad.d_bits.bitsToFloat());
  RehashPolicy._M_next_resize = NextResize.d_bits.getZExtValue();
  for (unsigned Index = 1; Index < Arguments.size(); Index++)
  {
    if (!Arguments[Index].isBits())
    {
      return fail("a malformed hash table");
    }
  }
  auto getNumber = [&](unsigned Index) { return Arguments[Index].d_bits.getZExtValue(); };
  if (Arguments.size() == 2)
  {
    Result = RuntimeValue::fromBits(APInt(64, RehashPolicy._M_next_bkt(getNumber(1))));
  }
  else
  {
    auto [NeedsRehash, BucketCount] = RehashPolicy._M_need_rehash(getNumber(1), getNumber(2), getNumber(3));
    Result = RuntimeValue::fromElements({RuntimeValue::fromBits(APInt(8, NeedsRehash)),
                                         RuntimeValue::fromBits(APInt(64, NeedsRehash ? BucketCount : 0))});
  }
  return store(NextResizeField, SizeType, RuntimeValue::fromBits(APInt(64, RehashPolicy._M_next_resize)));
#else
  return fail("a hash table from another standard library");
#endif
}

bool IrInterpreter::callByteFunction(StringRef Name, const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result)
{
  if (!Arguments[0].isAddress())
  {
    return fail("a bad library call");
  }
  const MemoryAddress First = Arguments[0].d_address;
  auto getNumber = [&](unsigned Index) { return Arguments[Index].d_bits.getZExtValue(); };
  std::string FirstBytes, SecondBytes;
  if (Name == "strlen")
  {
    do
    {
      if (!readBytes(First.advancedBy(FirstBytes.size()), 1, FirstBytes))
      {
        return false;
      }
    } while (FirstBytes.back());
    Result = RuntimeValue::fromBits(APInt(64, FirstBytes.size() - 1));
    return true;
  }
  if (Name == "memchr")
  {
    return fail("a call to memchr");
  }
  if (Name == "_ZSt11_Hash_bytesPKvmm")
  {
    if (!Arguments[1].isBits() || !Arguments[2].isBits() || !readBytes(First, getNumber(1), FirstBytes))
    {
      return fail("a bad hash call");
    }
    Result = RuntimeValue::fromBits(APInt(64, std::_Hash_bytes(FirstBytes.data(), FirstBytes.size(), getNumber(2))));
    return true;
  }
  // memcmp and bcmp
  if (!Arguments[1].isAddress() || !Arguments[2].isBits() || !readBytes(First, getNumber(2), FirstBytes) ||
      !readBytes(Arguments[1].d_address, getNumber(2), SecondBytes))
  {
    return fail("a bad library call");
  }
  int Order = FirstBytes.compare(SecondBytes);
  Result = RuntimeValue::fromBits(APInt(32, Order < 0 ? -1 : Order > 0, true));
  return true;
}

bool IrInterpreter::callByName(Function *Callee, std::vector<RuntimeValue> &Arguments, RuntimeValue &Result)
{
  const uint64_t MaxAllocation = 1u << 24;
  const StringRef Name = Callee->getName();
  if (Name == "_Znwm" || Name == "_Znam")
  {
    if (!allBits(Arguments, 1) || Arguments[0].d_bits.getZExtValue() > MaxAllocation)
    {
      return fail("a very large allocation");
    }
    Result = RuntimeValue::fromAddress({addBlock(MemoryBlock::Kind::Heap, Arguments[0].d_bits.getZExtValue()), 0});
    return true;
  }
  if (Name == "_ZdlPv" || Name == "_ZdlPvm" || Name == "_ZdaPv" || Name == "_ZdaPvm")
  {
    if (!Arguments[0].isAddress())
    {
      return fail("a bad delete");
    }
    const MemoryAddress Deleted = Arguments[0].d_address;
    if (Deleted.isNull())
    {
      return true;
    }
    MemoryBlock &Block = d_memory[Deleted.d_block];
    if (Block.d_kind != MemoryBlock::Kind::Heap || Block.d_isFreed || Deleted.d_offset)
    {
      return fail("a bad delete");
    }
    Block.d_isFreed = true;
    return true;
  }
  if (Name == "__cxa_atexit")
  {
    if (!Arguments[0].isAddress() || !Arguments[1].isAddress() ||
        d_memory[Arguments[0].d_address.d_block].d_kind != MemoryBlock::Kind::Function)
    {
      return fail("an unusual exit handler");
    }
    d_exitHandlers.push_back(
        {cast<Function>(d_memory[Arguments[0].d_address.d_block].d_global), Arguments[1].d_address});
    Result = RuntimeValue::fromBits(APInt(32, 0));
    return true;
  }
  if (Name == "_ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_")
  {
    if (!allBits(Arguments, 1) || !Arguments[1].isAddress() || !Arguments[2].isAddress() || !Arguments[3].isAddress())
    {
      return fail("a malformed tree");
    }
    return insertTreeNode(!Arguments[0].d_bits.isZero(), Arguments[1].d_address, Arguments[2].d_address,
                          Arguments[3].d_address);
  }
  if (Name.starts_with("_ZSt18_Rb_tree_decrement") || Name.starts_with("_ZSt18_Rb_tree_increment"))
  {
    return Arguments[0].isAddress() ? stepTreeIterator(Arguments[0].d_address, Name.contains("increment"), Result)
                                    : fail("a malformed tree");
  }
#ifdef __GLIBCXX__
  if (Name == "_ZNKSt8__detail20_Prime_rehash_policy11_M_next_bktEm" ||
      Name == "_ZNKSt8__detail20_Prime_rehash_policy14_M_need_rehashEmmm")
  {
    return callHashTablePolicy(Arguments, Result);
  }
#endif
  if (Name == "_ZSt11_Hash_bytesPKvmm" || Name == "memcmp" || Name == "bcmp" || Name == "strlen" || Name == "memchr")
  {
    return callByteFunction(Name, Arguments, Result);
  }
  if (Callee->isDeclaration())
  {
    return fail("a call to " + Name + ", whose code is not visible");
  }
  return execute(Callee, Arguments, Result);
}

bool IrInterpreter::call(CallBase &Call, std::vector<RuntimeValue> &Arguments, RuntimeValue &Result)
{
  Function *Callee = Call.getCalledFunction();
  if (!Callee)
  {
    return fail("an indirect call");
  }
  for (unsigned Index = 0; Index < Arguments.size(); Index++)
  {
    if (Arguments[Index].isPoison() && Call.isPassingUndefUB(Index))
    {
      return fail("an uninitialised argument");
    }
  }
  if (auto *MemoryCall = dyn_cast<MemIntrinsic>(&Call))
  {
    return callMemoryIntrinsic(*MemoryCall, Arguments);
  }
  if (Callee->getIntrinsicID() != Intrinsic::not_intrinsic)
  {
    return callIntrinsic(Callee, Arguments, Result);
  }
  return callByName(Callee, Arguments, Result);
}

// --- execution --------------------------------------------------------------

std::optional<RuntimeValue> IrInterpreter::run(Function *Function, std::vector<RuntimeValue> Arguments)
{
  RuntimeValue Result;
  if (!d_failureReason.empty() || !execute(Function, Arguments, Result))
  {
    return std::nullopt;
  }
  return Result;
}

bool IrInterpreter::evaluateConstant(Constant *Constant, RuntimeValue &Result)
{
  if (auto *Integer = dyn_cast<ConstantInt>(Constant))
  {
    Result = RuntimeValue::fromBits(Integer->getValue());
    return true;
  }
  if (auto *Float = dyn_cast<ConstantFP>(Constant))
  {
    Result = RuntimeValue::fromBits(Float->getValueAPF().bitcastToAPInt());
    return true;
  }
  if (isa<ConstantPointerNull>(Constant))
  {
    Result = RuntimeValue::fromAddress({});
    return true;
  }
  if (isa<UndefValue>(Constant))
  {
    Result = RuntimeValue();
    return true;
  }
  if (Constant->getType()->isPointerTy())
  {
    APInt Offset(64, 0);
    auto *Base = Constant->stripAndAccumulateConstantOffsets(d_dataLayout, Offset, true);
    if (auto *Global = dyn_cast<GlobalValue>(Base))
    {
      Result = RuntimeValue::fromAddress({blockFor(Global), Offset.getSExtValue()});
      return true;
    }
  }
  if (Constant->getType()->isAggregateType())
  {
    std::vector<RuntimeValue> Elements;
    for (unsigned Index = 0; auto *Element = Constant->getAggregateElement(Index); Index++)
    {
      if (!evaluateConstant(Element, Elements.emplace_back()))
      {
        return false;
      }
    }
    Result = RuntimeValue::fromElements(std::move(Elements));
    return true;
  }
  return fail("a constant it cannot evaluate");
}

bool IrInterpreter::evaluateOperand(const ValueMap &Values, Value *Operand, RuntimeValue &Result)
{
  if (auto *ConstantOperand = dyn_cast<Constant>(Operand))
  {
    return evaluateConstant(ConstantOperand, Result);
  }
  auto Found = Values.find(Operand);
  if (Found == Values.end())
  {
    return fail("an unsupported value");
  }
  Result = Found->second;
  return true;
}

bool IrInterpreter::evaluateAddress(GEPOperator &Address, const ValueMap &Values, RuntimeValue &Result)
{
  SmallMapVector<Value *, APInt, 4> VariableOffsets;
  APInt Offset(64, 0);
  RuntimeValue Base;
  if (!Address.getType()->isPointerTy() || !Address.collectOffset(d_dataLayout, 64, VariableOffsets, Offset) ||
      !evaluateOperand(Values, Address.getPointerOperand(), Base))
  {
    return fail("unsupported address arithmetic");
  }
  for (auto &[Variable, Scale] : VariableOffsets)
  {
    RuntimeValue Index;
    if (!evaluateOperand(Values, Variable, Index))
    {
      return false;
    }
    if (!Index.isBits())
    {
      return fail("unsupported address arithmetic");
    }
    Offset += Index.d_bits.sextOrTrunc(64) * Scale;
  }
  if (Address.hasNoUnsignedWrap() && Offset.isNegative())
  {
    return fail("unsupported address arithmetic");
  }
  if (!Base.isAddress())
  {
    return true;
  }
  const MemoryAddress Moved = Base.d_address.advancedBy(Offset.getSExtValue());
  // An out-of-range address may be undefined behaviour; do not guess.
  bool IsOutOfRange = Moved.isNull() ? Moved.d_offset != 0
                                     : Moved.d_offset < 0 || uint64_t(Moved.d_offset) > d_memory[Moved.d_block].size();
  if (IsOutOfRange)
  {
    return fail("an out-of-range address");
  }
  Result = RuntimeValue::fromAddress(Moved);
  return true;
}

bool IrInterpreter::evaluateAggregate(Instruction &Inst, const ValueMap &Values, RuntimeValue &Result)
{
  auto *Extract = dyn_cast<ExtractValueInst>(&Inst);
  ArrayRef<unsigned> Indices = Extract ? Extract->getIndices() : cast<InsertValueInst>(Inst).getIndices();
  RuntimeValue Aggregate;
  if (Indices.size() != 1 || !evaluateOperand(Values, Inst.getOperand(0), Aggregate))
  {
    return fail("a nested aggregate");
  }
  if (Aggregate.isPoison())
  {
    auto *Struct = dyn_cast<StructType>(Inst.getOperand(0)->getType());
    if (!Struct)
    {
      return fail("a nested aggregate");
    }
    Aggregate = RuntimeValue::fromElements(std::vector<RuntimeValue>(Struct->getNumElements()));
  }
  RuntimeValue &Element = Aggregate.d_elements[Indices[0]];
  if (Extract)
  {
    Result = Element;
    return true;
  }
  if (!evaluateOperand(Values, Inst.getOperand(1), Element))
  {
    return false;
  }
  Result = Aggregate;
  return true;
}

bool IrInterpreter::evaluateComparison(ICmpInst &Compare, const RuntimeValue &Left, const RuntimeValue &Right,
                                       RuntimeValue &Result)
{
  if (Left.isBits() && Right.isBits())
  {
    if (Compare.hasSameSign() && Left.d_bits.isNegative() != Right.d_bits.isNegative())
    {
      return true; // poison
    }
    Result = RuntimeValue::fromBits(APInt(1, ICmpInst::compare(Left.d_bits, Right.d_bits, Compare.getPredicate())));
    return true;
  }
  if (Left.isAddress() && Right.isAddress())
  {
    const MemoryAddress First = Left.d_address, Second = Right.d_address;
    if (First.d_block == Second.d_block)
    {
      bool Holds = ICmpInst::compare(APInt(64, First.d_offset, true), APInt(64, Second.d_offset, true),
                                     Compare.getUnsignedPredicate());
      Result = RuntimeValue::fromBits(APInt(1, Holds));
      return true;
    }
    // Different objects differ, except that one-past-the-end is unknown.
    auto isInsideObject = [&](MemoryAddress Address) {
      const MemoryBlock &Block = d_memory[Address.d_block];
      return (Address.d_offset >= 0 && uint64_t(Address.d_offset) < Block.size()) ||
             Block.d_kind == MemoryBlock::Kind::Function;
    };
    bool KnownToDiffer = First.isNull() || Second.isNull() || (isInsideObject(First) && isInsideObject(Second));
    if (!Compare.isEquality() || !KnownToDiffer)
    {
      return fail("a comparison of unrelated addresses");
    }
    Result = RuntimeValue::fromBits(APInt(1, Compare.getPredicate() == ICmpInst::ICMP_NE));
    return true;
  }
  if (!Left.isPoison() && !Right.isPoison())
  {
    return fail("a comparison of an address and a number");
  }
  return true;
}

bool IrInterpreter::evaluateFloatArithmetic(BinaryOperator &Binary, const APInt &Left, const APInt &Right,
                                            RuntimeValue &Result)
{
  if (Binary.getFastMathFlags().any())
  {
    return fail("fast-math floating point");
  }
  const fltSemantics &Semantics = Binary.getType()->getFltSemantics();
  const auto Rounding = APFloat::rmNearestTiesToEven;
  APFloat Computed(Semantics, Left);
  const APFloat Operand(Semantics, Right);
  switch (Binary.getOpcode())
  {
  case Instruction::FAdd: Computed.add(Operand, Rounding); break;
  case Instruction::FSub: Computed.subtract(Operand, Rounding); break;
  case Instruction::FMul: Computed.multiply(Operand, Rounding); break;
  case Instruction::FDiv: Computed.divide(Operand, Rounding); break;
  default: return fail("unsupported floating point");
  }
  if (Computed.isNaN())
  {
    return fail("a NaN result");
  }
  Result = RuntimeValue::fromBits(Computed.bitcastToAPInt());
  return true;
}

bool IrInterpreter::evaluateIntegerArithmetic(BinaryOperator &Binary, const APInt &Left, const APInt &Right,
                                              RuntimeValue &Result)
{
  const unsigned Width = Left.getBitWidth();
  bool NoSignedWrap = false, NoUnsignedWrap = false, IsExact = false;
  if (auto *Overflowing = dyn_cast<OverflowingBinaryOperator>(&Binary))
  {
    NoSignedWrap = Overflowing->hasNoSignedWrap();
    NoUnsignedWrap = Overflowing->hasNoUnsignedWrap();
  }
  if (auto *PossiblyExact = dyn_cast<PossiblyExactOperator>(&Binary))
  {
    IsExact = PossiblyExact->isExact();
  }
  bool SignedOverflow = false, UnsignedOverflow = false, IsPoison = false;
  APInt Computed(Width, 0);
  const auto Opcode = Binary.getOpcode();
  switch (Opcode)
  {
  case Instruction::Add:
    Computed = Left.sadd_ov(Right, SignedOverflow);
    (void)Left.uadd_ov(Right, UnsignedOverflow);
    break;
  case Instruction::Sub:
    Computed = Left.ssub_ov(Right, SignedOverflow);
    (void)Left.usub_ov(Right, UnsignedOverflow);
    break;
  case Instruction::Mul:
    Computed = Left.smul_ov(Right, SignedOverflow);
    (void)Left.umul_ov(Right, UnsignedOverflow);
    break;
  case Instruction::And: Computed = Left & Right; break;
  case Instruction::Or:
    Computed = Left | Right;
    IsPoison = cast<PossiblyDisjointInst>(Binary).isDisjoint() && Left.intersects(Right);
    break;
  case Instruction::Xor: Computed = Left ^ Right; break;
  case Instruction::Shl:
    IsPoison = Right.uge(Width);
    if (IsPoison)
    {
      break;
    }
    Computed = Left.sshl_ov(Right, SignedOverflow);
    (void)Left.ushl_ov(Right, UnsignedOverflow);
    break;
  case Instruction::LShr:
  case Instruction::AShr:
    IsPoison = Right.uge(Width);
    if (IsPoison)
    {
      break;
    }
    Computed = Opcode == Instruction::LShr ? Left.lshr(Right) : Left.ashr(Right);
    IsPoison = IsExact && Computed.shl(Right) != Left;
    break;
  case Instruction::UDiv:
  case Instruction::URem:
  case Instruction::SDiv:
  case Instruction::SRem: {
    bool IsSigned = Opcode == Instruction::SDiv || Opcode == Instruction::SRem;
    if (Right.isZero() || (IsSigned && Left.isMinSignedValue() && Right.isAllOnes()))
    {
      return fail("an undefined division");
    }
    Computed = Opcode == Instruction::UDiv   ? Left.udiv(Right)
               : Opcode == Instruction::URem ? Left.urem(Right)
               : Opcode == Instruction::SDiv ? Left.sdiv(Right)
                                             : Left.srem(Right);
    IsPoison = IsExact && Computed * Right != Left;
    break;
  }
  default: return fail("an unsupported operation");
  }
  IsPoison |= (NoSignedWrap && SignedOverflow) || (NoUnsignedWrap && UnsignedOverflow);
  if (!IsPoison)
  {
    Result = RuntimeValue::fromBits(Computed);
  }
  return true;
}

bool IrInterpreter::evaluateBinary(BinaryOperator &Binary, const RuntimeValue &Left, const RuntimeValue &Right,
                                   RuntimeValue &Result)
{
  if (Left.isAddress() || Right.isAddress())
  {
    bool IsDistance = Binary.getOpcode() == Instruction::Sub && Left.isAddress() && Right.isAddress() &&
                      Left.d_address.d_block == Right.d_address.d_block;
    if (!IsDistance)
    {
      return fail("arithmetic on an address");
    }
    Result = RuntimeValue::fromBits(APInt(64, Left.d_address.d_offset - Right.d_address.d_offset, true));
    return true;
  }
  if (Left.isBits() && Right.isBits())
  {
    Type *Type = Binary.getType();
    if (Type->isFloatTy() || Type->isDoubleTy())
    {
      return evaluateFloatArithmetic(Binary, Left.d_bits, Right.d_bits, Result);
    }
    if (Type->isIntegerTy())
    {
      return evaluateIntegerArithmetic(Binary, Left.d_bits, Right.d_bits, Result);
    }
    return fail("a vector operation");
  }
  if (Binary.isIntDivRem())
  {
    return fail("an undefined division");
  }
  return true;
}

bool IrInterpreter::evaluateCast(CastInst &Cast, const RuntimeValue &Operand, RuntimeValue &Result)
{
  Type *Source = Cast.getSrcTy(), *Target = Cast.getDestTy();
  if (Target->isVectorTy() || Source->isVectorTy())
  {
    return fail("a vector operation");
  }
  if (Operand.isAddress())
  {
    if (!isa<PtrToIntInst>(Cast) && !isa<IntToPtrInst>(Cast))
    {
      return fail("arithmetic on an address");
    }
    if (d_dataLayout.getTypeSizeInBits(Target) != 64)
    {
      return fail("arithmetic on an address");
    }
    Result = Operand;
    return true;
  }
  if (!Operand.isBits())
  {
    return true;
  }
  const APInt &Bits = Operand.d_bits;
  const unsigned TargetWidth = Target->getPrimitiveSizeInBits();
  switch (Cast.getOpcode())
  {
  case Instruction::Trunc: {
    auto &Truncate = cast<TruncInst>(Cast);
    APInt Truncated = Bits.trunc(TargetWidth);
    bool IsPoison = (Truncate.hasNoUnsignedWrap() && Truncated.zext(Bits.getBitWidth()) != Bits) ||
                    (Truncate.hasNoSignedWrap() && Truncated.sext(Bits.getBitWidth()) != Bits);
    if (!IsPoison)
    {
      Result = RuntimeValue::fromBits(Truncated);
    }
    return true;
  }
  case Instruction::ZExt:
    if (!(Cast.hasNonNeg() && Bits.isNegative()))
    {
      Result = RuntimeValue::fromBits(Bits.zext(TargetWidth));
    }
    return true;
  case Instruction::SExt: Result = RuntimeValue::fromBits(Bits.sext(TargetWidth)); return true;
  case Instruction::BitCast: Result = Operand; return true;
  case Instruction::SIToFP:
  case Instruction::UIToFP: {
    if (!Target->isFloatTy() && !Target->isDoubleTy())
    {
      return fail("unsupported floating point");
    }
    if (isa<UIToFPInst>(Cast) && Cast.hasNonNeg() && Bits.isNegative())
    {
      return fail("unsupported floating point");
    }
    APFloat Converted(Target->getFltSemantics());
    Converted.convertFromAPInt(Bits, isa<SIToFPInst>(Cast), APFloat::rmNearestTiesToEven);
    Result = RuntimeValue::fromBits(Converted.bitcastToAPInt());
    return true;
  }
  case Instruction::FPToSI:
  case Instruction::FPToUI: {
    APSInt Converted(TargetWidth, isa<FPToUIInst>(Cast));
    bool IsExact = false;
    auto Status = APFloat(Source->getFltSemantics(), Bits).convertToInteger(Converted, APFloat::rmTowardZero, &IsExact);
    if (Status & APFloat::opInvalidOp)
    {
      return fail("an out-of-range conversion");
    }
    Result = RuntimeValue::fromBits(Converted);
    return true;
  }
  case Instruction::FPExt:
  case Instruction::FPTrunc: {
    APFloat Converted(Source->getFltSemantics(), Bits);
    bool LosesInformation = false;
    if (Cast.getFastMathFlags().any() || Converted.isNaN())
    {
      return fail("unsupported floating point");
    }
    Converted.convert(Target->getFltSemantics(), APFloat::rmNearestTiesToEven, &LosesInformation);
    Result = RuntimeValue::fromBits(Converted.bitcastToAPInt());
    return true;
  }
  case Instruction::IntToPtr:
    if (!Bits.isZero())
    {
      return fail("an integer used as a pointer");
    }
    Result = RuntimeValue::fromAddress({});
    return true;
  default: return fail("an unsupported conversion");
  }
}

// Everything except calls, local variables and control flow.
bool IrInterpreter::evaluateInstruction(Instruction &Inst, const ValueMap &Values, RuntimeValue &Result)
{
  if (auto *Load = dyn_cast<LoadInst>(&Inst))
  {
    RuntimeValue Address;
    if (!Load->isSimple())
    {
      return fail("a volatile or atomic access");
    }
    if (!evaluateOperand(Values, Load->getPointerOperand(), Address))
    {
      return false;
    }
    return (Address.isAddress() && load(Address.d_address, Inst.getType(), Result)) || fail("a bad load");
  }
  if (auto *Store = dyn_cast<StoreInst>(&Inst))
  {
    RuntimeValue Address, Stored;
    if (!Store->isSimple())
    {
      return fail("a volatile or atomic access");
    }
    if (!evaluateOperand(Values, Store->getPointerOperand(), Address) ||
        !evaluateOperand(Values, Store->getValueOperand(), Stored))
    {
      return false;
    }
    return (Address.isAddress() && store(Address.d_address, Store->getValueOperand()->getType(), Stored)) ||
           fail("a bad store");
  }
  if (auto *Address = dyn_cast<GEPOperator>(&Inst))
  {
    return evaluateAddress(*Address, Values, Result);
  }
  if (isa<ExtractValueInst>(Inst) || isa<InsertValueInst>(Inst))
  {
    return evaluateAggregate(Inst, Values, Result);
  }
  if (auto *Select = dyn_cast<SelectInst>(&Inst))
  {
    RuntimeValue Condition;
    if (!evaluateOperand(Values, Select->getCondition(), Condition))
    {
      return false;
    }
    if (!Condition.isBits() || Condition.d_bits.getBitWidth() != 1)
    {
      return fail("a decision on uninitialised data");
    }
    return evaluateOperand(Values, Condition.d_bits.isZero() ? Select->getFalseValue() : Select->getTrueValue(),
                           Result);
  }
  if (auto *Cast = dyn_cast<CastInst>(&Inst))
  {
    RuntimeValue Operand;
    return evaluateOperand(Values, Inst.getOperand(0), Operand) && evaluateCast(*Cast, Operand, Result);
  }
  if (isa<FreezeInst>(Inst))
  {
    if (!evaluateOperand(Values, Inst.getOperand(0), Result))
    {
      return false;
    }
    return !Result.isPoison() || fail("uninitialised data");
  }
  if (!isa<CmpInst>(Inst) && !isa<BinaryOperator>(Inst))
  {
    return fail(Twine("an unsupported operation (") + Inst.getOpcodeName() + ")");
  }
  RuntimeValue Left, Right;
  if (!evaluateOperand(Values, Inst.getOperand(0), Left) || !evaluateOperand(Values, Inst.getOperand(1), Right))
  {
    return false;
  }
  if (auto *Compare = dyn_cast<ICmpInst>(&Inst))
  {
    return evaluateComparison(*Compare, Left, Right, Result);
  }
  if (auto *Binary = dyn_cast<BinaryOperator>(&Inst))
  {
    return evaluateBinary(*Binary, Left, Right, Result);
  }
  auto &FloatCompare = cast<FCmpInst>(Inst);
  Type *OperandType = Inst.getOperand(0)->getType();
  if (!Left.isBits() || !Right.isBits() || FloatCompare.getFastMathFlags().any() || OperandType->isVectorTy())
  {
    return fail("unsupported floating point");
  }
  const fltSemantics &Semantics = OperandType->getFltSemantics();
  bool Holds =
      FCmpInst::compare(APFloat(Semantics, Left.d_bits), APFloat(Semantics, Right.d_bits), FloatCompare.getPredicate());
  Result = RuntimeValue::fromBits(APInt(1, Holds));
  return true;
}

bool IrInterpreter::execute(Function *Function, const std::vector<RuntimeValue> &Arguments, RuntimeValue &Result)
{
  const int MaxCallDepth = 200;
  if (++d_callDepth > MaxCallDepth)
  {
    return fail("very deep recursion");
  }
  if (Arguments.size() != Function->arg_size())
  {
    return fail("a call with a mismatched signature");
  }
  ValueMap Values;
  for (unsigned Index = 0; Index < Arguments.size(); Index++)
  {
    Values[Function->getArg(Index)] = Arguments[Index];
  }
  std::vector<int> StackBlocks;
  BasicBlock *Current = &Function->getEntryBlock(), *Previous = nullptr;
  while (true)
  {
    BasicBlock *Next = nullptr;
    std::vector<std::pair<PHINode *, RuntimeValue>> PhiValues; // all are read before any is written
    for (PHINode &Phi : Current->phis())
    {
      RuntimeValue Incoming;
      if (!evaluateOperand(Values, Phi.getIncomingValueForBlock(Previous), Incoming))
      {
        return false;
      }
      PhiValues.push_back({&Phi, Incoming});
    }
    for (auto &[Phi, Incoming] : PhiValues)
    {
      Values[Phi] = Incoming;
    }
    for (Instruction &Inst : *Current)
    {
      if (isa<PHINode>(Inst))
      {
        continue;
      }
      if (++d_executedSteps > d_maxSteps)
      {
        return fail("it takes too long to evaluate");
      }
      RuntimeValue Computed;
      if (auto *Return = dyn_cast<ReturnInst>(&Inst))
      {
        if (Return->getReturnValue() && !evaluateOperand(Values, Return->getReturnValue(), Result))
        {
          return false;
        }
        for (int Index : StackBlocks)
        {
          d_memory[Index].d_isFreed = true;
        }
        d_callDepth--;
        return true;
      }
      if (auto *Branch = dyn_cast<BranchInst>(&Inst))
      {
        if (Branch->isConditional())
        {
          if (!evaluateOperand(Values, Branch->getCondition(), Computed))
          {
            return false;
          }
          if (!Computed.isBits())
          {
            return fail("a decision on uninitialised data");
          }
        }
        Next = Branch->getSuccessor(Branch->isConditional() && Computed.d_bits.isZero());
      }
      else if (auto *Switch = dyn_cast<SwitchInst>(&Inst))
      {
        if (!evaluateOperand(Values, Switch->getCondition(), Computed))
        {
          return false;
        }
        if (!Computed.isBits())
        {
          return fail("a decision on uninitialised data");
        }
        auto *CaseValue = ConstantInt::get(d_module.getContext(), Computed.d_bits);
        Next = Switch->findCaseValue(CaseValue)->getCaseSuccessor();
      }
      else if (auto *Local = dyn_cast<AllocaInst>(&Inst))
      {
        auto Size = Local->getAllocationSize(d_dataLayout);
        if (!Size || Size->isScalable())
        {
          return fail("a variable-size local array");
        }
        StackBlocks.push_back(addBlock(MemoryBlock::Kind::Stack, *Size));
        Computed = RuntimeValue::fromAddress({StackBlocks.back(), 0});
      }
      else if (auto *Call = dyn_cast<CallBase>(&Inst))
      {
        if (isa<DbgInfoIntrinsic>(Call))
        {
          continue;
        }
        std::vector<RuntimeValue> CallArguments;
        for (Value *Argument : Call->args())
        {
          CallArguments.emplace_back();
          if (Argument->getType()->isMetadataTy())
          {
            continue;
          }
          if (!evaluateOperand(Values, Argument, CallArguments.back()))
          {
            return false;
          }
        }
        if (Call->isInlineAsm())
        {
          return fail("inline assembly");
        }
        if (!call(*Call, CallArguments, Computed))
        {
          return false;
        }
        if (auto *Invoke = dyn_cast<InvokeInst>(Call))
        {
          Next = Invoke->getNormalDest();
        }
      }
      else if (!evaluateInstruction(Inst, Values, Computed))
      {
        return false;
      }
      if (!Inst.getType()->isVoidTy())
      {
        Values[&Inst] = Computed;
      }
    }
    if (!Next)
    {
      return fail("an exception or unreachable code");
    }
    Previous = Current;
    Current = Next;
  }
}

} // namespace airec
