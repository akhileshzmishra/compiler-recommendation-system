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
const std::map<std::string, std::vector<unsigned>> readOnlyArguments = {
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

// Offset reduced to the range [0, stride).
int64_t wrapOffset(int64_t offset, int64_t stride) { return ((offset % stride) + stride) % stride; }

} // namespace

namespace airec {

PointerTracker::PointerTracker(GlobalVariable *object, Function *initializer, const std::vector<MemoryBlock> &memory)
    : d_object(object), d_initializer(initializer), d_memory(memory), d_dataLayout(object->getParent()->getDataLayout())
{
}

bool PointerTracker::fail(const Twine &reason, Value *location)
{
  if (d_failureReason.empty())
  {
    d_failureReason = reason.str();
    if (auto *inst = dyn_cast_or_null<Instruction>(location))
    {
      d_failureReason += " in " + inst->getFunction()->getName().str();
    }
  }
  return false;
}

bool PointerTracker::belongsToObject(int blockIndex) const
{
  const MemoryBlock &candidate = d_memory[blockIndex];
  return candidate.d_kind == MemoryBlock::Kind::Heap || candidate.d_global == d_object;
}

void PointerTracker::addTargets(Value *pointer, const std::set<PointerTarget> &targets, bool isFromObject)
{
  const size_t maxTargetsPerBlock = 16;
  PointerInfo &info = d_knownPointers[pointer];
  const std::set<PointerTarget> before = info.d_targets;
  for (const PointerTarget &target : targets)
  {
    // Addresses outside the block cannot be used for an access.
    if (!target.d_stride && (target.d_offset < 0 || uint64_t(target.d_offset) > d_memory[target.d_block].size()))
    {
      continue;
    }
    auto first = info.d_targets.lower_bound({target.d_block, INT64_MIN, INT64_MIN});
    auto last = info.d_targets.lower_bound({target.d_block + 1, INT64_MIN, INT64_MIN});
    auto coversTarget = [&](const PointerTarget &existing) {
      return existing.d_stride && target.d_stride % existing.d_stride == 0 &&
             (target.d_offset - existing.d_offset) % existing.d_stride == 0;
    };
    if (info.d_targets.count(target) || std::any_of(first, last, coversTarget))
    {
      continue;
    }
    if (size_t(std::distance(first, last)) < maxTargetsPerBlock)
    {
      info.d_targets.insert(target);
      continue;
    }
    // A pointer that steps through the block: keep the step, not each place.
    PointerTarget merged = target;
    for (auto existing = first; existing != last; ++existing)
    {
      merged.d_stride =
          std::gcd(std::gcd(merged.d_stride, existing->d_stride), std::abs(existing->d_offset - merged.d_offset));
    }
    if (merged.d_stride)
    {
      merged.d_offset = wrapOffset(merged.d_offset, merged.d_stride);
    }
    info.d_targets.erase(first, last);
    info.d_targets.insert(merged);
  }
  bool changed = info.d_targets != before || (isFromObject && !info.d_isFromObject);
  info.d_isFromObject |= isFromObject;
  if (changed)
  {
    d_trackedTargets += info.d_targets.size();
    d_pending.push_back(pointer);
  }
}

std::set<PointerTarget> PointerTracker::allPointersInObject() const
{
  std::set<PointerTarget> targets;
  for (size_t index = 0; index < d_memory.size(); index++)
  {
    if (belongsToObject(index))
    {
      for (auto &[slotOffset, storedPointer] : d_memory[index].d_pointers)
      {
        if (belongsToObject(storedPointer.d_block))
        {
          targets.insert({storedPointer.d_block, storedPointer.d_offset, 0});
        }
      }
    }
  }
  return targets;
}

bool PointerTracker::followCall(CallBase &call, Use &argumentUse, const PointerInfo &info)
{
  if (!call.isArgOperand(&argumentUse))
  {
    return call.isBundleOperand(&argumentUse) ? isa<AssumeInst>(call) || fail("passed in an operand bundle", &call)
                                              : fail("called as a function", &call);
  }
  unsigned argumentIndex = call.getArgOperandNo(&argumentUse);
  Function *callee = call.getCalledFunction();
  if (!callee)
  {
    return fail("passed to a function called through a pointer", &call);
  }
  if (auto *transfer = dyn_cast<MemTransferInst>(&call))
  {
    if (argumentIndex != 1 || transfer->isVolatile())
    {
      return fail("written to", &call);
    }
    auto *length = dyn_cast<ConstantInt>(transfer->getLength());
    bool copiesPointer = false;
    for (const PointerTarget &target : info.d_targets)
    {
      uint64_t size = length ? length->getZExtValue() : d_memory[target.d_block].size();
      visitStoredPointers(target, size, [&](MemoryAddress) { copiesPointer = true; });
    }
    return !copiesPointer || fail("copied together with the pointers inside it", &call);
  }
  switch (callee->getIntrinsicID())
  {
  case Intrinsic::lifetime_start:
  case Intrinsic::lifetime_end:
  case Intrinsic::assume:
  case Intrinsic::dbg_value:
  case Intrinsic::prefetch: return true;
  case Intrinsic::not_intrinsic: break;
  default: return fail("used by " + callee->getName(), &call);
  }
  std::string name = callee->getName().str();
  if (name == "memchr" && argumentIndex == 0)
  {
    std::set<PointerTarget> targets;
    for (const PointerTarget &target : info.d_targets)
    {
      targets.insert({target.d_block, target.d_offset, 1});
    }
    addTargets(&call, targets, info.d_isFromObject);
    return true;
  }
  if (name.rfind("_ZSt18_Rb_tree_increment", 0) == 0 || name.rfind("_ZSt18_Rb_tree_decrement", 0) == 0)
  {
    addTargets(&call, allPointersInObject(), info.d_isFromObject);
    return true;
  }
  if (auto found = readOnlyArguments.find(name); found != readOnlyArguments.end())
  {
    return is_contained(found->second, argumentIndex) || fail("changed by " + name, &call);
  }
  if (callee->isDeclaration() || callee->isVarArg() || argumentIndex >= callee->arg_size())
  {
    return fail("passed to " + name + ", whose code is not visible,", &call);
  }
  if (!callee->isDefinitionExact() && !callee->hasLinkOnceODRLinkage() && !callee->hasWeakODRLinkage())
  {
    return fail("passed to " + name + ", which may be replaced,", &call);
  }
  if (!callee->isDefinitionExact())
  {
    d_replaceableFunctions.insert(callee);
  }
  addTargets(callee->getArg(argumentIndex), info.d_targets, false);
  d_followedCalls.insert({&call, info.d_isFromObject});
  if (auto found = d_returnedPointers.find(callee); found != d_returnedPointers.end())
  {
    addTargets(&call, found->second.d_targets, found->second.d_isFromObject || info.d_isFromObject);
  }
  return true;
}

bool PointerTracker::followUses(Value *pointer, const PointerInfo &info)
{
  for (Use &pointerUse : pointer->uses())
  {
    User *user = pointerUse.getUser();
    if (auto *inst = dyn_cast<Instruction>(user); inst && inst->getFunction() == d_initializer)
    {
      continue;
    }
    if (auto *address = dyn_cast<GEPOperator>(user))
    {
      SmallMapVector<Value *, APInt, 4> variableOffsets;
      APInt constantOffset(64, 0);
      if (address->getType()->isVectorTy() ||
          !address->collectOffset(d_dataLayout, 64, variableOffsets, constantOffset))
      {
        return fail("unsupported address arithmetic", user);
      }
      int64_t variableStride = 0;
      for (auto &variableOffset : variableOffsets)
      {
        variableStride = std::gcd(variableStride, std::abs(variableOffset.second.getSExtValue()));
      }
      std::set<PointerTarget> targets;
      for (const PointerTarget &target : info.d_targets)
      {
        int64_t stride = std::gcd(target.d_stride, variableStride);
        int64_t offset = target.d_offset + constantOffset.getSExtValue();
        targets.insert({target.d_block, stride ? wrapOffset(offset, stride) : offset, stride});
      }
      addTargets(user, targets, info.d_isFromObject);
    }
    else if (isa<PHINode>(user) || isa<SelectInst>(user) || isa<FreezeInst>(user))
    {
      addTargets(user, info.d_targets, info.d_isFromObject);
    }
    else if (isa<ICmpInst>(user))
    {
      // Comparing addresses changes nothing.
    }
    else if (auto *addressAsNumber = dyn_cast<PtrToIntOperator>(user))
    {
      for (auto *numberUser : addressAsNumber->users())
      {
        auto *binary = dyn_cast<BinaryOperator>(numberUser);
        bool isPointerDifference = binary && binary->getOpcode() == Instruction::Sub &&
                                   isa<PtrToIntOperator>(binary->getOperand(0)) &&
                                   isa<PtrToIntOperator>(binary->getOperand(1));
        if (!isPointerDifference && !isa<ICmpInst>(numberUser))
        {
          return fail("its address is used as a number", numberUser);
        }
      }
    }
    else if (auto *load = dyn_cast<LoadInst>(user))
    {
      if (!load->isSimple())
      {
        return fail("a volatile or atomic read", user);
      }
      std::set<PointerTarget> targets;
      bool readsPointerAsData = false;
      uint64_t readSize = d_dataLayout.getTypeStoreSize(load->getType());
      for (const PointerTarget &target : info.d_targets)
      {
        visitStoredPointers(target, readSize, [&](MemoryAddress storedPointer) {
          if (!load->getType()->isPointerTy())
          {
            readsPointerAsData = true;
          }
          else if (belongsToObject(storedPointer.d_block))
          {
            targets.insert({storedPointer.d_block, storedPointer.d_offset, 0});
          }
        });
      }
      if (readsPointerAsData)
      {
        return fail("a pointer inside it is read as plain data", user);
      }
      if (!targets.empty())
      {
        addTargets(load, targets, info.d_isFromObject);
      }
    }
    else if (isa<StoreInst>(user))
    {
      return fail(pointerUse.getOperandNo() == 1 ? "written to" : "a pointer into it is stored", user);
    }
    else if (auto *returnInst = dyn_cast<ReturnInst>(user))
    {
      Function *returning = returnInst->getFunction();
      if (info.d_isFromObject && !returning->hasLocalLinkage())
      {
        return fail("a pointer into it is returned to other files", user);
      }
      PointerInfo &returned = d_returnedPointers[returning];
      returned.d_targets.insert(info.d_targets.begin(), info.d_targets.end());
      returned.d_isFromObject |= info.d_isFromObject;
      for (Use &functionUse : returning->uses())
      {
        auto *call = dyn_cast<CallBase>(functionUse.getUser());
        if (!call || !call->isCallee(&functionUse))
        {
          if (info.d_isFromObject)
          {
            return fail("a pointer into it is returned from a function whose address is taken", user);
          }
          continue;
        }
        bool passesObject = d_followedCalls.count({call, true});
        if (returned.d_isFromObject || passesObject || d_followedCalls.count({call, false}))
        {
          addTargets(call, returned.d_targets, returned.d_isFromObject || passesObject);
        }
      }
    }
    else if (auto *call = dyn_cast<CallBase>(user))
    {
      if (!followCall(*call, pointerUse, info))
      {
        return false;
      }
    }
    else if (isa<Constant>(user))
    {
      if (!isa<GlobalValue>(user) && user->use_empty())
      {
        continue; // left over
      }
      return fail("another global variable points to it");
    }
    else
    {
      return fail("used in an unsupported way", user);
    }
  }
  return true;
}

bool PointerTracker::run(int rootBlock)
{
  const size_t maxTrackedTargets = 5000000;
  addTargets(d_object, {{rootBlock, 0, 0}}, true);
  while (!d_pending.empty())
  {
    if (d_trackedTargets > maxTrackedTargets)
    {
      return fail("too much memory to follow");
    }
    Value *pointer = d_pending.back();
    d_pending.pop_back();
    // A copy, because following a use can add targets to this same pointer.
    const PointerInfo info = d_knownPointers[pointer];
    if (!followUses(pointer, info))
    {
      return false;
    }
  }
  return true;
}

} // namespace airec
