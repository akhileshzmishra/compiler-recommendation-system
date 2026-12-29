// The starting point is the exact memory the initialiser produced (from
// IrInterpreter). Every pointer the program can obtain from the object is followed,
// with the exact set of places it can point to. Reads are fine. Anything that
// could write, free, or hide the pointer from this analysis is a rejection.
// It knows nothing about containers; only a few library functions by name.
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Operator.h>
#include <numeric>
#include <two-phase-opt/plugin/proof/PointerTracker.h>
using namespace llvm;

namespace {

// Library functions that only read through the listed arguments.
const std::map<std::string, std::vector<unsigned>> ReadOnlyArguments = {
    {"memcmp", {0, 1}},
    {"bcmp", {0, 1}},
    {"strlen", {0}},
    {"strcmp", {0, 1}},
    {"puts", {0}},
    {"_ZSt11_Hash_bytesPKvmm", {0}},
    {"_ZSt16__ostream_insertIcSt11char_traitsIcEERSt13basic_ostreamIT_T0_ES6_PKS3_l", {1}},
    {"_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE9_M_appendEPKcm", {1}},
    {"_ZNKSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE7compareEPKc", {0, 1}},
};

// Offset reduced to the range [0, Stride).
int64_t wrapOffset(int64_t Offset, int64_t Stride) { return ((Offset % Stride) + Stride) % Stride; }

} // namespace

namespace airec {

PointerTracker::PointerTracker(GlobalVariable *Object, Function *Initializer, const std::vector<MemoryBlock> &Memory)
    : d_object(Object), d_initializer(Initializer), d_memory(Memory), d_dataLayout(Object->getParent()->getDataLayout())
{
}

bool PointerTracker::fail(const Twine &Reason, Value *Location)
{
  if (d_failureReason.empty())
  {
    d_failureReason = Reason.str();
    if (auto *Inst = dyn_cast_or_null<Instruction>(Location))
    {
      d_failureReason += " in " + Inst->getFunction()->getName().str();
    }
  }
  return false;
}

bool PointerTracker::belongsToObject(int BlockIndex) const
{
  const MemoryBlock &Candidate = d_memory[BlockIndex];
  return Candidate.d_kind == MemoryBlock::Kind::Heap || Candidate.d_global == d_object;
}

void PointerTracker::addTargets(Value *Pointer, const std::set<PointerTarget> &Targets, bool IsFromObject)
{
  const size_t MaxTargetsPerBlock = 16;
  PointerInfo &Info = d_knownPointers[Pointer];
  const std::set<PointerTarget> Before = Info.d_targets;
  for (const PointerTarget &Target : Targets)
  {
    // Addresses outside the block cannot be used for an access.
    if (!Target.d_stride && (Target.d_offset < 0 || uint64_t(Target.d_offset) > d_memory[Target.d_block].size()))
    {
      continue;
    }
    auto First = Info.d_targets.lower_bound({Target.d_block, INT64_MIN, INT64_MIN});
    auto Last = Info.d_targets.lower_bound({Target.d_block + 1, INT64_MIN, INT64_MIN});
    auto coversTarget = [&](const PointerTarget &Existing) {
      return Existing.d_stride && Target.d_stride % Existing.d_stride == 0 &&
             (Target.d_offset - Existing.d_offset) % Existing.d_stride == 0;
    };
    if (Info.d_targets.count(Target) || std::any_of(First, Last, coversTarget))
    {
      continue;
    }
    if (size_t(std::distance(First, Last)) < MaxTargetsPerBlock)
    {
      Info.d_targets.insert(Target);
      continue;
    }
    // A pointer that steps through the block: keep the step, not each place.
    PointerTarget Merged = Target;
    for (auto Existing = First; Existing != Last; ++Existing)
    {
      Merged.d_stride =
          std::gcd(std::gcd(Merged.d_stride, Existing->d_stride), std::abs(Existing->d_offset - Merged.d_offset));
    }
    if (Merged.d_stride)
    {
      Merged.d_offset = wrapOffset(Merged.d_offset, Merged.d_stride);
    }
    Info.d_targets.erase(First, Last);
    Info.d_targets.insert(Merged);
  }
  bool Changed = Info.d_targets != Before || (IsFromObject && !Info.d_isFromObject);
  Info.d_isFromObject |= IsFromObject;
  if (Changed)
  {
    d_trackedTargets += Info.d_targets.size();
    d_pending.push_back(Pointer);
  }
}

std::set<PointerTarget> PointerTracker::allPointersInObject() const
{
  std::set<PointerTarget> Targets;
  for (size_t Index = 0; Index < d_memory.size(); Index++)
  {
    if (belongsToObject(Index))
    {
      for (auto &[SlotOffset, StoredPointer] : d_memory[Index].d_pointers)
      {
        if (belongsToObject(StoredPointer.d_block))
        {
          Targets.insert({StoredPointer.d_block, StoredPointer.d_offset, 0});
        }
      }
    }
  }
  return Targets;
}

bool PointerTracker::followCall(CallBase &Call, Use &ArgumentUse, const PointerInfo &Info)
{
  if (!Call.isArgOperand(&ArgumentUse))
  {
    return Call.isBundleOperand(&ArgumentUse) ? isa<AssumeInst>(Call) || fail("passed in an operand bundle", &Call)
                                              : fail("called as a function", &Call);
  }
  unsigned ArgumentIndex = Call.getArgOperandNo(&ArgumentUse);
  Function *Callee = Call.getCalledFunction();
  if (!Callee)
  {
    return fail("passed to a function called through a pointer", &Call);
  }
  if (auto *Transfer = dyn_cast<MemTransferInst>(&Call))
  {
    if (ArgumentIndex != 1 || Transfer->isVolatile())
    {
      return fail("written to", &Call);
    }
    auto *Length = dyn_cast<ConstantInt>(Transfer->getLength());
    bool CopiesPointer = false;
    for (const PointerTarget &Target : Info.d_targets)
    {
      uint64_t Size = Length ? Length->getZExtValue() : d_memory[Target.d_block].size();
      visitStoredPointers(Target, Size, [&](MemoryAddress) { CopiesPointer = true; });
    }
    return !CopiesPointer || fail("copied together with the pointers inside it", &Call);
  }
  switch (Callee->getIntrinsicID())
  {
  case Intrinsic::lifetime_start:
  case Intrinsic::lifetime_end:
  case Intrinsic::assume:
  case Intrinsic::dbg_value:
  case Intrinsic::prefetch: return true;
  case Intrinsic::not_intrinsic: break;
  default: return fail("used by " + Callee->getName(), &Call);
  }
  std::string Name = Callee->getName().str();
  if (Name == "memchr" && ArgumentIndex == 0)
  {
    std::set<PointerTarget> Targets;
    for (const PointerTarget &Target : Info.d_targets)
    {
      Targets.insert({Target.d_block, Target.d_offset, 1});
    }
    addTargets(&Call, Targets, Info.d_isFromObject);
    return true;
  }
  if (Name.rfind("_ZSt18_Rb_tree_increment", 0) == 0 || Name.rfind("_ZSt18_Rb_tree_decrement", 0) == 0)
  {
    addTargets(&Call, allPointersInObject(), Info.d_isFromObject);
    return true;
  }
  if (auto Found = ReadOnlyArguments.find(Name); Found != ReadOnlyArguments.end())
  {
    return is_contained(Found->second, ArgumentIndex) || fail("changed by " + Name, &Call);
  }
  if (Callee->isDeclaration() || Callee->isVarArg() || ArgumentIndex >= Callee->arg_size())
  {
    return fail("passed to " + Name + ", whose code is not visible,", &Call);
  }
  if (!Callee->isDefinitionExact() && !Callee->hasLinkOnceODRLinkage() && !Callee->hasWeakODRLinkage())
  {
    return fail("passed to " + Name + ", which may be replaced,", &Call);
  }
  if (!Callee->isDefinitionExact())
  {
    d_replaceableFunctions.insert(Callee);
  }
  addTargets(Callee->getArg(ArgumentIndex), Info.d_targets, false);
  d_followedCalls.insert({&Call, Info.d_isFromObject});
  if (auto Found = d_returnedPointers.find(Callee); Found != d_returnedPointers.end())
  {
    addTargets(&Call, Found->second.d_targets, Found->second.d_isFromObject || Info.d_isFromObject);
  }
  return true;
}

bool PointerTracker::followUses(Value *Pointer, const PointerInfo &Info)
{
  for (Use &PointerUse : Pointer->uses())
  {
    User *User = PointerUse.getUser();
    if (auto *Inst = dyn_cast<Instruction>(User); Inst && Inst->getFunction() == d_initializer)
    {
      continue;
    }
    if (auto *Address = dyn_cast<GEPOperator>(User))
    {
      SmallMapVector<Value *, APInt, 4> VariableOffsets;
      APInt ConstantOffset(64, 0);
      if (Address->getType()->isVectorTy() ||
          !Address->collectOffset(d_dataLayout, 64, VariableOffsets, ConstantOffset))
      {
        return fail("unsupported address arithmetic", User);
      }
      int64_t VariableStride = 0;
      for (auto &VariableOffset : VariableOffsets)
      {
        VariableStride = std::gcd(VariableStride, std::abs(VariableOffset.second.getSExtValue()));
      }
      std::set<PointerTarget> Targets;
      for (const PointerTarget &Target : Info.d_targets)
      {
        int64_t Stride = std::gcd(Target.d_stride, VariableStride);
        int64_t Offset = Target.d_offset + ConstantOffset.getSExtValue();
        Targets.insert({Target.d_block, Stride ? wrapOffset(Offset, Stride) : Offset, Stride});
      }
      addTargets(User, Targets, Info.d_isFromObject);
    }
    else if (isa<PHINode>(User) || isa<SelectInst>(User) || isa<FreezeInst>(User))
    {
      addTargets(User, Info.d_targets, Info.d_isFromObject);
    }
    else if (isa<ICmpInst>(User))
    {
      // Comparing addresses changes nothing.
    }
    else if (auto *AddressAsNumber = dyn_cast<PtrToIntOperator>(User))
    {
      for (auto *NumberUser : AddressAsNumber->users())
      {
        auto *Binary = dyn_cast<BinaryOperator>(NumberUser);
        bool IsPointerDifference = Binary && Binary->getOpcode() == Instruction::Sub &&
                                   isa<PtrToIntOperator>(Binary->getOperand(0)) &&
                                   isa<PtrToIntOperator>(Binary->getOperand(1));
        if (!IsPointerDifference && !isa<ICmpInst>(NumberUser))
        {
          return fail("its address is used as a number", NumberUser);
        }
      }
    }
    else if (auto *Load = dyn_cast<LoadInst>(User))
    {
      if (!Load->isSimple())
      {
        return fail("a volatile or atomic read", User);
      }
      std::set<PointerTarget> Targets;
      bool ReadsPointerAsData = false;
      uint64_t ReadSize = d_dataLayout.getTypeStoreSize(Load->getType());
      for (const PointerTarget &Target : Info.d_targets)
      {
        visitStoredPointers(Target, ReadSize, [&](MemoryAddress StoredPointer) {
          if (!Load->getType()->isPointerTy())
          {
            ReadsPointerAsData = true;
          }
          else if (belongsToObject(StoredPointer.d_block))
          {
            Targets.insert({StoredPointer.d_block, StoredPointer.d_offset, 0});
          }
        });
      }
      if (ReadsPointerAsData)
      {
        return fail("a pointer inside it is read as plain data", User);
      }
      if (!Targets.empty())
      {
        addTargets(Load, Targets, Info.d_isFromObject);
      }
    }
    else if (isa<StoreInst>(User))
    {
      return fail(PointerUse.getOperandNo() == 1 ? "written to" : "a pointer into it is stored", User);
    }
    else if (auto *Return = dyn_cast<ReturnInst>(User))
    {
      Function *Returning = Return->getFunction();
      if (Info.d_isFromObject && !Returning->hasLocalLinkage())
      {
        return fail("a pointer into it is returned to other files", User);
      }
      PointerInfo &Returned = d_returnedPointers[Returning];
      Returned.d_targets.insert(Info.d_targets.begin(), Info.d_targets.end());
      Returned.d_isFromObject |= Info.d_isFromObject;
      for (Use &FunctionUse : Returning->uses())
      {
        auto *Call = dyn_cast<CallBase>(FunctionUse.getUser());
        if (!Call || !Call->isCallee(&FunctionUse))
        {
          if (Info.d_isFromObject)
          {
            return fail("a pointer into it is returned from a function whose address is taken", User);
          }
          continue;
        }
        bool PassesObject = d_followedCalls.count({Call, true});
        if (Returned.d_isFromObject || PassesObject || d_followedCalls.count({Call, false}))
        {
          addTargets(Call, Returned.d_targets, Returned.d_isFromObject || PassesObject);
        }
      }
    }
    else if (auto *Call = dyn_cast<CallBase>(User))
    {
      if (!followCall(*Call, PointerUse, Info))
      {
        return false;
      }
    }
    else if (isa<Constant>(User))
    {
      if (!isa<GlobalValue>(User) && User->use_empty())
      {
        continue; // left over
      }
      return fail("another global variable points to it");
    }
    else
    {
      return fail("used in an unsupported way", User);
    }
  }
  return true;
}

bool PointerTracker::run(int RootBlock)
{
  const size_t MaxTrackedTargets = 5000000;
  addTargets(d_object, {{RootBlock, 0, 0}}, true);
  while (!d_pending.empty())
  {
    if (d_trackedTargets > MaxTrackedTargets)
    {
      return fail("too much memory to follow");
    }
    Value *Pointer = d_pending.back();
    d_pending.pop_back();
    // A copy, because following a use can add targets to this same pointer.
    const PointerInfo Info = d_knownPointers[Pointer];
    if (!followUses(Pointer, Info))
    {
      return false;
    }
  }
  return true;
}

} // namespace airec
