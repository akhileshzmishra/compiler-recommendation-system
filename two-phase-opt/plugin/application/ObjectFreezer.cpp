#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <two-phase-opt/plugin/application/ObjectFreezer.h>
#include <two-phase-opt/plugin/interpreter/IrInterpreter.h>
#include <two-phase-opt/plugin/proof/ProofUtil.h>
using namespace llvm;

namespace airec {

Function *ObjectFreezer::findInitializer(GlobalVariable *object)
{
  for (Function &startUp : *object->getParent())
  {
    if (!startUp.getName().starts_with("_GLOBAL__sub_I"))
    {
      continue;
    }
    for (BasicBlock &block : startUp)
    {
      for (Instruction &inst : block)
      {
        auto *call = dyn_cast<CallBase>(&inst);
        Function *callee = call ? call->getCalledFunction() : nullptr;
        if (!callee || !callee->hasLocalLinkage() || !callee->hasOneUse() || !callee->arg_empty() ||
            callee->isDeclaration())
        {
          continue;
        }
        for (User *objectUser : object->users())
        {
          if (auto *userInst = dyn_cast<Instruction>(objectUser); userInst && userInst->getFunction() == callee)
          {
            return callee;
          }
        }
      }
    }
  }
  return nullptr;
}

std::optional<std::string> ObjectFreezer::evaluateInitializer()
{
  const uint64_t maxSteps = 20000000;
  IrInterpreter interpreter(d_module, maxSteps);
  d_object->removeDeadConstantUsers();
  d_rootBlock = interpreter.allowWrites(d_object);
  if (!interpreter.run(d_initializer, {}))
  {
    return "its start-up code could not be evaluated: " + interpreter.failureReason();
  }
  d_memory = interpreter.memory();
  const std::vector<IrInterpreter::ExitHandler> exitHandlers = interpreter.takeExitHandlers();
  if (exitHandlers.size() > 1)
  {
    return "its start-up code sets up more than one object";
  }
  for (const IrInterpreter::ExitHandler &handler : exitHandlers)
  {
    if (!(handler.d_argument == MemoryAddress{d_rootBlock, 0}))
    {
      return "its exit code belongs to something else";
    }
    if (!interpreter.run(handler.d_function, {RuntimeValue::fromAddress(handler.d_argument)}) ||
        !interpreter.exitHandlers().empty())
    {
      return "its destructor does more than free memory: " + interpreter.failureReason();
    }
  }
  return std::nullopt;
}

std::optional<std::string> ObjectFreezer::collectReachableBlocks()
{
  const uint64_t maxBytes = 1u << 22;
  std::vector<int> pending{d_rootBlock};
  d_reachableBlocks = {d_rootBlock};
  while (!pending.empty())
  {
    const MemoryBlock &block = d_memory[pending.back()];
    pending.pop_back();
    d_reachableBytes += block.size();
    for (auto &[offset, pointer] : block.d_pointers)
    {
      const MemoryBlock &target = d_memory[pointer.d_block];
      if (target.d_kind == MemoryBlock::Kind::Stack || target.d_isFreed)
      {
        return "it keeps a pointer to memory that is gone";
      }
      if (target.d_kind == MemoryBlock::Kind::Heap && d_reachableBlocks.insert(pointer.d_block).second)
      {
        pending.push_back(pointer.d_block);
      }
    }
  }
  for (size_t index = 0; index < d_memory.size(); index++)
  {
    if (d_memory[index].d_kind == MemoryBlock::Kind::Heap && !d_memory[index].d_isFreed &&
        !d_reachableBlocks.count(index))
    {
      return "its start-up code leaks memory";
    }
  }
  if (d_reachableBytes > maxBytes)
  {
    return "it is larger than 4 MB";
  }
  return std::nullopt;
}

void ObjectFreezer::declareNewGlobals()
{
  LLVMContext &context = d_module.getContext();
  Type *pointerType = PointerType::getUnqual(context), *byteType = Type::getInt8Ty(context);
  d_newGlobals.assign(d_memory.size(), nullptr);
  d_newTypes.assign(d_memory.size(), nullptr);
  for (int index : d_reachableBlocks)
  {
    // Alternates between plain bytes and pointers.
    std::vector<Type *> fields;
    int64_t position = 0;
    const int64_t size = d_memory[index].size();
    for (auto &[offset, pointer] : d_memory[index].d_pointers)
    {
      if (offset > position)
      {
        fields.push_back(ArrayType::get(byteType, offset - position));
      }
      fields.push_back(pointerType);
      position = offset + MemoryBlock::d_pointerSize;
    }
    if (size > position)
    {
      fields.push_back(ArrayType::get(byteType, size - position));
    }
    const bool isRoot = index == d_rootBlock;
    d_newTypes[index] = StructType::get(context, fields, true);
    d_newGlobals[index] = new GlobalVariable(d_module, d_newTypes[index], true, GlobalValue::InternalLinkage, nullptr,
                                             isRoot ? "" : d_object->getName() + ".data");
    d_newGlobals[index]->setAlignment(isRoot ? std::max(d_object->getAlign().valueOrOne(), Align(8)) : Align(16));
  }
}

Constant *ObjectFreezer::makeInitialValue(int blockIndex, const std::vector<GlobalVariable *> &globalOfBlock) const
{
  LLVMContext &context = d_module.getContext();
  const MemoryBlock &block = d_memory[blockIndex];
  std::vector<Constant *> fields;
  int64_t position = 0;
  auto addBytesUpTo = [&](int64_t end) {
    if (end > position)
    {
      fields.push_back(
          ConstantDataArray::get(context, ArrayRef<uint8_t>(block.d_bytes).slice(position, end - position)));
    }
    position = end;
  };
  for (auto &[offset, pointer] : block.d_pointers)
  {
    addBytesUpTo(offset);
    Constant *target = globalOfBlock[pointer.d_block];
    Constant *distance = ConstantInt::getSigned(Type::getInt64Ty(context), pointer.d_offset);
    fields.push_back(ConstantExpr::getGetElementPtr(Type::getInt8Ty(context), target, distance));
    position = offset + MemoryBlock::d_pointerSize;
  }
  addBytesUpTo(block.size());
  return ConstantStruct::get(d_newTypes[blockIndex], fields);
}

std::optional<std::string> ObjectFreezer::fillNewGlobals()
{
  for (int index : d_reachableBlocks)
  {
    // Pointers to other globals keep their original target.
    std::vector<GlobalVariable *> globalOfBlock = d_newGlobals;
    bool holdsFunctionPointer = false;
    for (auto &[offset, pointer] : d_memory[index].d_pointers)
    {
      GlobalVariable *&target = globalOfBlock[pointer.d_block];
      if (!target)
      {
        target = dyn_cast_or_null<GlobalVariable>(d_memory[pointer.d_block].d_global);
      }
      holdsFunctionPointer |= !target;
    }
    if (holdsFunctionPointer)
    { // nothing uses the new globals yet, so they can go
      for (int declared : d_reachableBlocks)
      {
        d_newGlobals[declared]->dropAllReferences();
      }
      for (int declared : d_reachableBlocks)
      {
        d_newGlobals[declared]->eraseFromParent();
      }
      return "it holds a function pointer";
    }
    d_newGlobals[index]->setInitializer(makeInitialValue(index, globalOfBlock));
  }
  return std::nullopt;
}

void ObjectFreezer::collectChangedFunctions()
{
  std::vector<User *> pending(d_object->user_begin(), d_object->user_end());
  while (!pending.empty())
  {
    User *current = pending.back();
    pending.pop_back();
    if (auto *inst = dyn_cast<Instruction>(current))
    {
      d_changedFunctions.insert(inst->getFunction());
    }
    else if (isa<ConstantExpr>(current))
    {
      pending.insert(pending.end(), current->user_begin(), current->user_end());
    }
  }
  d_changedFunctions.erase(d_initializer);
}

void ObjectFreezer::removeInitializer()
{
  auto *call = cast<CallBase>(*d_initializer->user_begin());
  if (auto *invoke = dyn_cast<InvokeInst>(call))
  {
    BranchInst::Create(invoke->getNormalDest(), invoke->getIterator());
    invoke->getUnwindDest()->removePredecessor(invoke->getParent());
  }
  call->eraseFromParent();
  d_initializer->eraseFromParent();
}

ApplyResult ObjectFreezer::run()
{
  if (auto reason = evaluateInitializer())
  {
    return ApplyResult::rejected(*reason);
  }
  if (auto reason = collectReachableBlocks())
  {
    return ApplyResult::rejected(*reason);
  }
  if (auto reason = ProofUtil::whyMutable(d_object, d_initializer, d_memory, d_rootBlock))
  {
    return ApplyResult::rejected("it may change: " + *reason);
  }
  declareNewGlobals();
  if (auto reason = fillNewGlobals())
  {
    return ApplyResult::rejected(*reason);
  }
  collectChangedFunctions();
  removeInitializer();
  const std::string name = d_object->getName().str();
  GlobalVariable *replacement = d_newGlobals[d_rootBlock];
  d_object->replaceAllUsesWith(replacement);
  d_object->eraseFromParent();
  replacement->setName(name);
  return ApplyResult::applied(std::to_string(d_reachableBytes) + " bytes in " +
                              std::to_string(d_reachableBlocks.size()) + " blocks became constant data");
}

} // namespace airec
