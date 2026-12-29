#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <two-phase-opt/plugin/application/ObjectFreezer.h>
#include <two-phase-opt/plugin/interpreter/IrInterpreter.h>
#include <two-phase-opt/plugin/proof/ProofUtil.h>
using namespace llvm;

namespace airec {

Function *ObjectFreezer::findInitializer(GlobalVariable *Object)
{
  for (Function &StartUp : *Object->getParent())
  {
    if (!StartUp.getName().starts_with("_GLOBAL__sub_I"))
    {
      continue;
    }
    for (BasicBlock &Block : StartUp)
    {
      for (Instruction &Inst : Block)
      {
        auto *Call = dyn_cast<CallBase>(&Inst);
        Function *Callee = Call ? Call->getCalledFunction() : nullptr;
        if (!Callee || !Callee->hasLocalLinkage() || !Callee->hasOneUse() || !Callee->arg_empty() ||
            Callee->isDeclaration())
        {
          continue;
        }
        for (User *ObjectUser : Object->users())
        {
          if (auto *UserInst = dyn_cast<Instruction>(ObjectUser); UserInst && UserInst->getFunction() == Callee)
          {
            return Callee;
          }
        }
      }
    }
  }
  return nullptr;
}

std::optional<std::string> ObjectFreezer::evaluateInitializer()
{
  const uint64_t MaxSteps = 20000000;
  IrInterpreter Interpreter(d_module, MaxSteps);
  d_object->removeDeadConstantUsers();
  d_rootBlock = Interpreter.allowWrites(d_object);
  if (!Interpreter.run(d_initializer, {}))
  {
    return "its start-up code could not be evaluated: " + Interpreter.failureReason();
  }
  d_memory = Interpreter.memory();
  const std::vector<IrInterpreter::ExitHandler> ExitHandlers = Interpreter.takeExitHandlers();
  if (ExitHandlers.size() > 1)
  {
    return "its start-up code sets up more than one object";
  }
  for (const IrInterpreter::ExitHandler &Handler : ExitHandlers)
  {
    if (!(Handler.d_argument == MemoryAddress{d_rootBlock, 0}))
    {
      return "its exit code belongs to something else";
    }
    if (!Interpreter.run(Handler.d_function, {RuntimeValue::fromAddress(Handler.d_argument)}) ||
        !Interpreter.exitHandlers().empty())
    {
      return "its destructor does more than free memory: " + Interpreter.failureReason();
    }
  }
  return std::nullopt;
}

std::optional<std::string> ObjectFreezer::collectReachableBlocks()
{
  const uint64_t MaxBytes = 1u << 22;
  std::vector<int> Pending{d_rootBlock};
  d_reachableBlocks = {d_rootBlock};
  while (!Pending.empty())
  {
    const MemoryBlock &Block = d_memory[Pending.back()];
    Pending.pop_back();
    d_reachableBytes += Block.size();
    for (auto &[Offset, Pointer] : Block.d_pointers)
    {
      const MemoryBlock &Target = d_memory[Pointer.d_block];
      if (Target.d_kind == MemoryBlock::Kind::Stack || Target.d_isFreed)
      {
        return "it keeps a pointer to memory that is gone";
      }
      if (Target.d_kind == MemoryBlock::Kind::Heap && d_reachableBlocks.insert(Pointer.d_block).second)
      {
        Pending.push_back(Pointer.d_block);
      }
    }
  }
  for (size_t Index = 0; Index < d_memory.size(); Index++)
  {
    if (d_memory[Index].d_kind == MemoryBlock::Kind::Heap && !d_memory[Index].d_isFreed &&
        !d_reachableBlocks.count(Index))
    {
      return "its start-up code leaks memory";
    }
  }
  if (d_reachableBytes > MaxBytes)
  {
    return "it is larger than 4 MB";
  }
  return std::nullopt;
}

void ObjectFreezer::declareNewGlobals()
{
  LLVMContext &Context = d_module.getContext();
  Type *PointerType = PointerType::getUnqual(Context), *ByteType = Type::getInt8Ty(Context);
  d_newGlobals.assign(d_memory.size(), nullptr);
  d_newTypes.assign(d_memory.size(), nullptr);
  for (int Index : d_reachableBlocks)
  {
    // Alternates between plain bytes and pointers.
    std::vector<Type *> Fields;
    int64_t Position = 0;
    const int64_t Size = d_memory[Index].size();
    for (auto &[Offset, Pointer] : d_memory[Index].d_pointers)
    {
      if (Offset > Position)
      {
        Fields.push_back(ArrayType::get(ByteType, Offset - Position));
      }
      Fields.push_back(PointerType);
      Position = Offset + MemoryBlock::PointerSize;
    }
    if (Size > Position)
    {
      Fields.push_back(ArrayType::get(ByteType, Size - Position));
    }
    const bool IsRoot = Index == d_rootBlock;
    d_newTypes[Index] = StructType::get(Context, Fields, true);
    d_newGlobals[Index] = new GlobalVariable(d_module, d_newTypes[Index], true, GlobalValue::InternalLinkage, nullptr,
                                             IsRoot ? "" : d_object->getName() + ".data");
    d_newGlobals[Index]->setAlignment(IsRoot ? std::max(d_object->getAlign().valueOrOne(), Align(8)) : Align(16));
  }
}

Constant *ObjectFreezer::makeInitialValue(int BlockIndex, const std::vector<GlobalVariable *> &GlobalOfBlock) const
{
  LLVMContext &Context = d_module.getContext();
  const MemoryBlock &Block = d_memory[BlockIndex];
  std::vector<Constant *> Fields;
  int64_t Position = 0;
  auto addBytesUpTo = [&](int64_t End) {
    if (End > Position)
    {
      Fields.push_back(
          ConstantDataArray::get(Context, ArrayRef<uint8_t>(Block.d_bytes).slice(Position, End - Position)));
    }
    Position = End;
  };
  for (auto &[Offset, Pointer] : Block.d_pointers)
  {
    addBytesUpTo(Offset);
    Constant *Target = GlobalOfBlock[Pointer.d_block];
    Constant *Distance = ConstantInt::getSigned(Type::getInt64Ty(Context), Pointer.d_offset);
    Fields.push_back(ConstantExpr::getGetElementPtr(Type::getInt8Ty(Context), Target, Distance));
    Position = Offset + MemoryBlock::PointerSize;
  }
  addBytesUpTo(Block.size());
  return ConstantStruct::get(d_newTypes[BlockIndex], Fields);
}

std::optional<std::string> ObjectFreezer::fillNewGlobals()
{
  for (int Index : d_reachableBlocks)
  {
    // Pointers to other globals keep their original target.
    std::vector<GlobalVariable *> GlobalOfBlock = d_newGlobals;
    bool HoldsFunctionPointer = false;
    for (auto &[Offset, Pointer] : d_memory[Index].d_pointers)
    {
      GlobalVariable *&Target = GlobalOfBlock[Pointer.d_block];
      if (!Target)
      {
        Target = dyn_cast_or_null<GlobalVariable>(d_memory[Pointer.d_block].d_global);
      }
      HoldsFunctionPointer |= !Target;
    }
    if (HoldsFunctionPointer)
    { // nothing uses the new globals yet, so they can go
      for (int Declared : d_reachableBlocks)
      {
        d_newGlobals[Declared]->dropAllReferences();
      }
      for (int Declared : d_reachableBlocks)
      {
        d_newGlobals[Declared]->eraseFromParent();
      }
      return "it holds a function pointer";
    }
    d_newGlobals[Index]->setInitializer(makeInitialValue(Index, GlobalOfBlock));
  }
  return std::nullopt;
}

void ObjectFreezer::collectChangedFunctions()
{
  std::vector<User *> Pending(d_object->user_begin(), d_object->user_end());
  while (!Pending.empty())
  {
    User *Current = Pending.back();
    Pending.pop_back();
    if (auto *Inst = dyn_cast<Instruction>(Current))
    {
      d_changedFunctions.insert(Inst->getFunction());
    }
    else if (isa<ConstantExpr>(Current))
    {
      Pending.insert(Pending.end(), Current->user_begin(), Current->user_end());
    }
  }
  d_changedFunctions.erase(d_initializer);
}

void ObjectFreezer::removeInitializer()
{
  auto *Call = cast<CallBase>(*d_initializer->user_begin());
  if (auto *Invoke = dyn_cast<InvokeInst>(Call))
  {
    BranchInst::Create(Invoke->getNormalDest(), Invoke->getIterator());
    Invoke->getUnwindDest()->removePredecessor(Invoke->getParent());
  }
  Call->eraseFromParent();
  d_initializer->eraseFromParent();
}

ApplyResult ObjectFreezer::run()
{
  if (auto Reason = evaluateInitializer())
  {
    return ApplyResult::rejected(*Reason);
  }
  if (auto Reason = collectReachableBlocks())
  {
    return ApplyResult::rejected(*Reason);
  }
  if (auto Reason = ProofUtil::whyMutable(d_object, d_initializer, d_memory, d_rootBlock))
  {
    return ApplyResult::rejected("it may change: " + *Reason);
  }
  declareNewGlobals();
  if (auto Reason = fillNewGlobals())
  {
    return ApplyResult::rejected(*Reason);
  }
  collectChangedFunctions();
  removeInitializer();
  const std::string Name = d_object->getName().str();
  GlobalVariable *Replacement = d_newGlobals[d_rootBlock];
  d_object->replaceAllUsesWith(Replacement);
  d_object->eraseFromParent();
  Replacement->setName(Name);
  return ApplyResult::applied(std::to_string(d_reachableBytes) + " bytes in " +
                              std::to_string(d_reachableBlocks.size()) + " blocks became constant data");
}

} // namespace airec
