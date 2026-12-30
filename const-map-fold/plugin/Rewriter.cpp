// IR half: runs before the optimiser. For every map proved constant it
//   1. builds the finished red-black tree as constant data,
//   2. removes the run-time construction and destruction,
//   3. redirects at/find/count/contains to a generated switch.
// LLVM's normal passes then fold constant keys and lower the switch.
#include <algorithm>
#include <const-map-fold/plugin/Rewriter.h>
#include <cstdint>
#include <llvm/ADT/STLExtras.h>
#include <llvm/ADT/bit.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/MathExtras.h>
#include <llvm/Support/raw_ostream.h>

using namespace llvm;

namespace {

constexpr unsigned headerOffset = 8; // _M_header inside std::map
constexpr unsigned nodesOffset = 48; // nodes follow the std::map object

} // namespace

namespace cmf {

Rewriter::Rewriter(Module &module, const MapInfo &info)
    : d_module(module), d_context(module.getContext()), d_info(info), d_int8Type(Type::getInt8Ty(d_context)),
      d_int32Type(Type::getInt32Ty(d_context)), d_int64Type(Type::getInt64Ty(d_context)),
      d_pointerType(PointerType::getUnqual(d_context))
{
}

bool Rewriter::run()
{
  d_oldMap = d_module.getNamedGlobal(d_info.d_name);
  if (!d_oldMap || !d_oldMap->hasInitializer() ||
      d_module.getDataLayout().getTypeAllocSize(d_oldMap->getValueType()) != 48 ||
      !(d_oldMap->hasLocalLinkage() || d_oldMap->hasExternalLinkage()))
  {
    return note("left alone: variable not found in the generated code");
  }
  if (!removeConstruction())
  {
    return note("left alone: construction code not recognised");
  }
  buildData();
  unsigned lookupCount = redirectCalls();
  return note("constant data for " + std::to_string(d_info.d_elements.size()) + " elements, " +
              std::to_string(lookupCount) + " lookups rewritten");
}

bool Rewriter::note(const std::string &message)
{
  if (cmf::report)
  {
    errs() << "const-map-fold: " << d_info.d_name << ": " << message << "\n";
  }
  return true;
}

bool Rewriter::removeConstruction()
{
  Function *constructingFunction = nullptr;
  for (User *user : d_oldMap->users())
  {
    if (auto *call = dyn_cast<CallBase>(user))
    {
      if (Function *callee = call->getCalledFunction();
          callee && call->arg_size() && call->getArgOperand(0) == d_oldMap &&
          callee->getName().starts_with("_ZNSt3map") &&
          (callee->getName().contains("EEC2E") || callee->getName().contains("EEC1E")))
      {
        if (constructingFunction)
        {
          return false;
        }
        constructingFunction = call->getFunction();
      }
    }
  }
  if (!constructingFunction)
  {
    return false;
  }
  if (!d_info.d_isStaticLocal)
  {
    if (!constructingFunction->getName().starts_with("__cxx_global_var_init"))
    {
      return false;
    }
    GlobalValue::LinkageTypes linkage = constructingFunction->getLinkage();
    constructingFunction->deleteBody();
    constructingFunction->setLinkage(linkage);
    constructingFunction->setPersonalityFn(nullptr);
    ReturnInst::Create(d_context, BasicBlock::Create(d_context, "", constructingFunction));
    return true;
  }
  // Function-local static: pretend the guard always says "done".
  GlobalVariable *guard = d_module.getNamedGlobal("_ZGV" + d_info.d_name.substr(2));
  if (!guard)
  {
    return false;
  }
  SmallVector<LoadInst *, 2> loads;
  for (User *user : guard->users())
  {
    if (auto *load = dyn_cast<LoadInst>(user); load && load->getFunction() == constructingFunction)
    {
      loads.push_back(load);
    }
  }
  if (loads.empty())
  {
    return false;
  }
  for (LoadInst *load : loads)
  {
    load->replaceAllUsesWith(ConstantInt::get(load->getType(), 1));
    load->eraseFromParent();
  }
  return true;
}

Constant *Rewriter::at(GlobalVariable *global, uint64_t offset)
{
  return ConstantExpr::getInBoundsGetElementPtr(d_int8Type, global, ConstantInt::get(d_int64Type, offset));
}

Constant *Rewriter::header() { return at(d_newMap, headerOffset); }

Constant *Rewriter::node(int position)
{
  return position < 0 ? static_cast<Constant *>(ConstantPointerNull::get(d_pointerType))
                      : at(d_newMap, nodesOffset + uint64_t(position) * d_info.d_nodeSize);
}

Constant *Rewriter::bytes(StringRef text)
{
  auto *initializer = ConstantDataArray::getString(d_context, text, /*AddNull=*/true);
  auto *global =
      new GlobalVariable(d_module, initializer->getType(), true, GlobalValue::PrivateLinkage, initializer, "cmf.str");
  global->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  global->setAlignment(Align(1));
  return global;
}

void Rewriter::emit(const Component &component, uint64_t offset, SmallVectorImpl<Constant *> &fields)
{
  switch (component.d_kind)
  {
  case Kind::Int:
    fields.push_back(ConstantInt::get(IntegerType::get(d_context, component.d_bits), component.d_number));
    break;
  case Kind::Float:
    fields.push_back(ConstantFP::get(d_context, APFloat(APFloat::IEEEsingle(), APInt(32, component.d_number))));
    break;
  case Kind::Double:
    fields.push_back(ConstantFP::get(d_context, APFloat(APFloat::IEEEdouble(), APInt(64, component.d_number))));
    break;
  case Kind::NullPtr: fields.push_back(ConstantPointerNull::get(d_pointerType)); break;
  case Kind::CStr: // d_text holds the literal without its final NUL
    fields.push_back(bytes(component.d_text));
    break;
  case Kind::StdString: {
    size_t length = component.d_text.size();
    if (length <= 15)
    {
      std::string buffer = component.d_text;
      buffer.resize(16, '\0');
      fields.push_back(at(d_newMap, offset + 16));
      fields.push_back(ConstantInt::get(d_int64Type, length));
      fields.push_back(ConstantDataArray::getString(d_context, buffer, false));
    }
    else
    {
      fields.push_back(bytes(component.d_text));
      fields.push_back(ConstantInt::get(d_int64Type, length)); // size
      fields.push_back(ConstantInt::get(d_int64Type, length)); // capacity
      fields.push_back(ConstantInt::get(d_int64Type, 0));
    }
    break;
  }
  }
}

void Rewriter::pad(uint64_t &offset, uint64_t target, SmallVectorImpl<Constant *> &fields)
{
  if (target > offset)
  {
    fields.push_back(Constant::getNullValue(ArrayType::get(d_int8Type, target - offset)));
  }
  offset = target;
}

int Rewriter::link(std::vector<Links> &links, int low, int high, int parent, unsigned depth)
{
  if (low >= high)
  {
    return -1;
  }
  int middle = low + (high - low) / 2;
  links[middle].d_parent = parent;
  links[middle].d_depth = depth;
  links[middle].d_left = link(links, low, middle, middle, depth + 1);
  links[middle].d_right = link(links, middle + 1, high, middle, depth + 1);
  return middle;
}

void Rewriter::buildData()
{
  int count = d_info.d_elements.size();
  Type *padding = ArrayType::get(d_int8Type, 4);
  // Stand-in while the initialiser, which points into itself, is built.
  auto *placeholderType = ArrayType::get(d_int8Type, nodesOffset + uint64_t(count) * d_info.d_nodeSize);
  d_newMap = new GlobalVariable(d_module, placeholderType, true, GlobalValue::InternalLinkage,
                                Constant::getNullValue(placeholderType), "");

  std::vector<Links> links(count);
  int root = link(links, 0, count, -1, 0);
  unsigned deepest = 0;
  for (const Links &nodeLinks : links)
  {
    deepest = std::max(deepest, nodeLinks.d_depth);
  }
  // Red-black colouring: only an incomplete last level is red, so a copy of
  // the map can be modified safely.
  bool isLastLevelFull = isPowerOf2_64(uint64_t(count) + 1);

  // comparator+pad, colour, pad, parent, leftmost, rightmost, count
  SmallVector<Constant *> parts = {ConstantStruct::getAnon(
      d_context,
      {ConstantInt::get(d_int64Type, 0), ConstantInt::get(d_int32Type, 0), Constant::getNullValue(padding), node(root),
       count ? node(0) : header(), count ? node(count - 1) : header(), ConstantInt::get(d_int64Type, count)},
      /*Packed=*/true)};
  for (int position = 0; position < count; ++position)
  {
    const Links &nodeLinks = links[position];
    uint64_t nodeOffset = nodesOffset + uint64_t(position) * d_info.d_nodeSize;
    bool isRed = nodeLinks.d_depth == deepest && !isLastLevelFull;
    SmallVector<Constant *> fields = {ConstantInt::get(d_int32Type, isRed ? 0 : 1), Constant::getNullValue(padding),
                                      nodeLinks.d_parent < 0 ? header() : node(nodeLinks.d_parent),
                                      node(nodeLinks.d_left), node(nodeLinks.d_right)};
    uint64_t offset = 32;
    pad(offset, d_info.d_keyOffset, fields);
    emit(d_info.d_elements[position].first, nodeOffset + offset, fields);
    offset += d_info.d_keySize;
    pad(offset, d_info.d_valueOffset, fields);
    emit(d_info.d_elements[position].second, nodeOffset + offset, fields);
    offset += d_info.d_valueSize;
    pad(offset, d_info.d_nodeSize, fields);
    parts.push_back(ConstantStruct::getAnon(d_context, fields, /*Packed=*/true));
  }
  Constant *initializer = ConstantStruct::getAnon(d_context, parts, /*Packed=*/true);
  auto *finishedMap = new GlobalVariable(d_module, initializer->getType(), /*isConstant=*/true, d_oldMap->getLinkage(),
                                         nullptr, "", d_oldMap);
  finishedMap->setInitializer(initializer);
  finishedMap->setAlignment(Align(8));
  finishedMap->setDSOLocal(d_oldMap->isDSOLocal());
  finishedMap->setVisibility(d_oldMap->getVisibility());
  finishedMap->copyMetadata(d_oldMap, 0);
  d_newMap->replaceAllUsesWith(finishedMap);
  d_newMap->eraseFromParent();
  d_newMap = finishedMap;
  d_oldMap->replaceAllUsesWith(d_newMap);
  d_newMap->takeName(d_oldMap);
  d_oldMap->eraseFromParent();
}

Function *Rewriter::index()
{
  if (d_indexFunction)
  {
    return d_indexFunction;
  }
  SmallVector<Type *> parameterTypes;
  if (stringKey())
  {
    parameterTypes = {d_pointerType, d_int64Type};
  }
  else
  {
    parameterTypes = {IntegerType::get(d_context, d_info.d_elements[0].first.d_bits)};
  }
  d_indexFunction = Function::Create(FunctionType::get(d_int64Type, parameterTypes, false),
                                     GlobalValue::InternalLinkage, d_info.d_name + ".index", d_module);
  d_indexFunction->addFnAttr(Attribute::AlwaysInline);
  d_indexFunction->addFnAttr(Attribute::NoUnwind);
  auto *entry = BasicBlock::Create(d_context, "", d_indexFunction);
  auto *miss = BasicBlock::Create(d_context, "miss", d_indexFunction);
  ReturnInst::Create(d_context, ConstantInt::getSigned(d_int64Type, -1), miss);
  IRBuilder<> builder(entry);
  if (!stringKey())
  {
    auto *keyType = cast<IntegerType>(parameterTypes[0]);
    if (sparse() && hashLookup(builder, miss))
    {
      return d_indexFunction;
    }
    auto *switchInst = builder.CreateSwitch(d_indexFunction->getArg(0), miss, d_info.d_elements.size());
    for (size_t position = 0; position < d_info.d_elements.size(); ++position)
    {
      switchInst->addCase(ConstantInt::get(keyType, d_info.d_elements[position].first.d_number), found(position));
    }
    return d_indexFunction;
  }
  std::map<size_t, std::vector<size_t>> positionsByLength;
  for (size_t position = 0; position < d_info.d_elements.size(); ++position)
  {
    positionsByLength[d_info.d_elements[position].first.d_text.size()].push_back(position);
  }
  auto *switchInst = builder.CreateSwitch(d_indexFunction->getArg(1), miss, positionsByLength.size());
  for (auto &[length, positions] : positionsByLength)
  {
    switchInst->addCase(ConstantInt::get(cast<IntegerType>(d_int64Type), length),
                        matchBytes(positions, length, 0, miss));
  }
  return d_indexFunction;
}

bool Rewriter::sparse() const
{
  size_t count = d_info.d_elements.size();
  if (count < 6)
  {
    return false;
  }
  uint64_t low = UINT64_MAX, high = 0; // spread, allowing for signed keys
  uint64_t signedLow = UINT64_MAX, signedHigh = 0, signBit = 1ull << (d_info.d_elements[0].first.d_bits - 1);
  for (auto &element : d_info.d_elements)
  {
    low = std::min(low, element.first.d_number);
    high = std::max(high, element.first.d_number);
    signedLow = std::min(signedLow, element.first.d_number ^ signBit);
    signedHigh = std::max(signedHigh, element.first.d_number ^ signBit);
  }
  return std::min(high - low, signedHigh - signedLow) / 2 > count;
}

bool Rewriter::hashLookup(IRBuilder<> &builder, BasicBlock *miss)
{
  constexpr uint64_t slotMultiplier = 0x9E3779B97F4A7C15ull, bucketMultiplier = 0xC2B2AE3D27D4EB4Full;
  size_t count = d_info.d_elements.size();
  unsigned slotBits = Log2_64_Ceil(count + count / 4), bucketBits = std::max(1u, Log2_64_Ceil(count) - 1);
  std::vector<std::vector<uint32_t>> buckets(size_t(1) << bucketBits);
  for (size_t position = 0; position < count; ++position)
  {
    buckets[d_info.d_elements[position].first.d_number * bucketMultiplier >> (64 - bucketBits)].push_back(position);
  }
  std::vector<uint32_t> order(buckets.size());
  for (size_t position = 0; position < order.size(); ++position)
  {
    order[position] = position;
  }
  std::stable_sort(order.begin(), order.end(),
                   [&](uint32_t left, uint32_t right) { return buckets[left].size() > buckets[right].size(); });
  std::vector<bool> used(size_t(1) << slotBits);
  std::vector<uint32_t> slots(used.size(), 0); // unused slots name element 0
  std::vector<uint16_t> shift(buckets.size(), 0);
  for (uint32_t bucket : order)
  {
    if (buckets[bucket].empty())
    {
      break;
    }
    bool placed = false;
    for (uint32_t displacement = 0; displacement < 65536 && !placed; ++displacement)
    {
      SmallVector<uint64_t, 8> candidates;
      for (uint32_t position : buckets[bucket])
      {
        uint64_t keyValue = d_info.d_elements[position].first.d_number;
        uint64_t slot = (keyValue * slotMultiplier + displacement * (keyValue * bucketMultiplier)) >> (64 - slotBits);
        if (used[slot] || is_contained(candidates, slot))
        {
          break;
        }
        candidates.push_back(slot);
      }
      if (candidates.size() != buckets[bucket].size())
      {
        continue;
      }
      for (size_t candidateIndex = 0; candidateIndex < candidates.size(); ++candidateIndex)
      {
        used[candidates[candidateIndex]] = true;
        slots[candidates[candidateIndex]] = buckets[bucket][candidateIndex];
      }
      shift[bucket] = displacement;
      placed = true;
    }
    if (!placed)
    {
      return false; // fall back to the switch
    }
  }
  auto table = [&](Constant *initializer, const char *name) {
    auto *global = new GlobalVariable(d_module, initializer->getType(), true, GlobalValue::InternalLinkage, initializer,
                                      d_info.d_name + name);
    global->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
    return global;
  };
  auto *shiftTable = table(ConstantDataArray::get(d_context, shift), ".shift");
  auto *slotTable = table(ConstantDataArray::get(d_context, slots), ".slots");
  Value *key = d_indexFunction->getArg(0);
  Value *wideKey = builder.CreateZExt(key, d_int64Type);
  Value *bucketHash = builder.CreateMul(wideKey, ConstantInt::get(d_int64Type, bucketMultiplier));
  Value *displacement = builder.CreateLoad(
      builder.getInt16Ty(),
      builder.CreateInBoundsGEP(builder.getInt16Ty(), shiftTable, builder.CreateLShr(bucketHash, 64 - bucketBits)));
  Value *slotHash = builder.CreateAdd(builder.CreateMul(wideKey, ConstantInt::get(d_int64Type, slotMultiplier)),
                                      builder.CreateMul(builder.CreateZExt(displacement, d_int64Type), bucketHash));
  Value *position = builder.CreateZExt(
      builder.CreateLoad(
          d_int32Type, builder.CreateInBoundsGEP(d_int32Type, slotTable, builder.CreateLShr(slotHash, 64 - slotBits))),
      d_int64Type);
  Value *offset = builder.CreateNUWAdd(builder.CreateNUWMul(position, ConstantInt::get(d_int64Type, d_info.d_nodeSize)),
                                       ConstantInt::get(d_int64Type, nodesOffset + d_info.d_keyOffset));
  Value *storedKey = builder.CreateLoad(key->getType(), builder.CreateInBoundsGEP(d_int8Type, d_newMap, offset));
  auto *hit = BasicBlock::Create(d_context, "hit", d_indexFunction);
  builder.CreateCondBr(builder.CreateICmpEQ(storedKey, key), hit, miss);
  ReturnInst::Create(d_context, position, hit);
  return true;
}

BasicBlock *Rewriter::found(size_t position)
{
  auto *block = BasicBlock::Create(d_context, "", d_indexFunction);
  ReturnInst::Create(d_context, ConstantInt::get(d_int64Type, position), block);
  return block;
}

BasicBlock *Rewriter::matchBytes(const std::vector<size_t> &positions, size_t length, size_t offset, BasicBlock *miss)
{
  if (offset >= length)
  {
    return found(positions.front());
  }
  unsigned width = std::min<uint64_t>(8, bit_floor(uint64_t(length)));
  size_t start = std::min<size_t>(offset, length - width);
  std::map<uint64_t, std::vector<size_t>> groups;
  for (size_t position : positions)
  {
    uint64_t chunkValue = 0;
    for (unsigned byte = 0; byte < width; ++byte)
    {
      chunkValue |= uint64_t(uint8_t(d_info.d_elements[position].first.d_text[start + byte])) << (8 * byte);
    }
    groups[chunkValue].push_back(position);
  }
  auto *block = BasicBlock::Create(d_context, "", d_indexFunction);
  IRBuilder<> builder(block);
  auto *chunkType = IntegerType::get(d_context, width * 8);
  Value *chunk = builder.CreateAlignedLoad(
      chunkType, builder.CreateConstInBoundsGEP1_64(d_int8Type, d_indexFunction->getArg(0), start), Align(1));
  auto *switchInst = builder.CreateSwitch(chunk, miss, groups.size());
  for (auto &[chunkValue, group] : groups)
  {
    switchInst->addCase(ConstantInt::get(chunkType, chunkValue), matchBytes(group, length, start + width, miss));
  }
  return block;
}

Value *Rewriter::result(IRBuilder<> &builder, Op operation, Value *position, Type *returnType)
{
  if (operation == Op::Count || operation == Op::Contains)
  {
    return ConstantInt::get(returnType, 1);
  }
  Value *offset = builder.CreateNUWMul(position, ConstantInt::get(d_int64Type, d_info.d_nodeSize));
  offset = builder.CreateNUWAdd(
      offset, ConstantInt::get(d_int64Type, nodesOffset + (operation == Op::At ? d_info.d_valueOffset : 0)));
  return builder.CreateGEP(d_int8Type, d_newMap, offset, "",
                           GEPNoWrapFlags::inBounds() | GEPNoWrapFlags::noUnsignedWrap());
}

Function *Rewriter::helper(Op operation, Type *returnType)
{
  Function *&function = d_helpers[operation];
  if (function)
  {
    return function;
  }
  static const char *suffixes[] = {".at", ".find", ".count", ".contains"};
  bool isEmpty = d_info.d_elements.empty();
  SmallVector<Type *> parameterTypes;
  if (!isEmpty)
  {
    parameterTypes.assign(index()->getFunctionType()->param_begin(), index()->getFunctionType()->param_end());
  }
  function = Function::Create(FunctionType::get(returnType, parameterTypes, false), GlobalValue::InternalLinkage,
                              d_info.d_name + suffixes[int(operation)], d_module);
  function->addFnAttr(Attribute::InlineHint);
  auto *entry = BasicBlock::Create(d_context, "", function);
  auto *miss = BasicBlock::Create(d_context, "miss", function);
  IRBuilder<> builder(entry);
  if (isEmpty)
  {
    builder.CreateBr(miss);
  }
  else
  {
    auto *hit = BasicBlock::Create(d_context, "hit", function);
    SmallVector<Value *> arguments;
    for (Argument &argument : function->args())
    {
      arguments.push_back(&argument);
    }
    Value *position = builder.CreateCall(index(), arguments);
    builder.CreateCondBr(builder.CreateICmpSLT(position, ConstantInt::get(d_int64Type, 0)), miss, hit);
    builder.SetInsertPoint(hit);
    builder.CreateRet(result(builder, operation, position, returnType));
  }
  builder.SetInsertPoint(miss);
  if (operation == Op::At)
  {
    FunctionCallee throwFunction =
        d_module.getOrInsertFunction("_ZSt20__throw_out_of_rangePKc", Type::getVoidTy(d_context), d_pointerType);
    builder.CreateCall(throwFunction, {bytes("map::at")})->setDoesNotReturn();
    builder.CreateUnreachable();
  }
  else if (operation == Op::Find)
  {
    builder.CreateRet(header());
  }
  else
  {
    builder.CreateRet(ConstantInt::get(returnType, 0));
  }
  return function;
}

std::optional<StringRef> Rewriter::literalKey(Value *key, CallBase *lookup)
{
  auto *storage = dyn_cast<AllocaInst>(key);
  if (!storage)
  {
    return std::nullopt;
  }
  std::optional<StringRef> literal;
  for (User *user : storage->users())
  {
    auto *call = dyn_cast<CallBase>(user);
    if (!call)
    {
      return std::nullopt;
    }
    if (call == lookup || call->isLifetimeStartOrEnd())
    {
      continue;
    }
    Function *callee = call->getCalledFunction();
    if (!callee || call->getArgOperand(0) != storage)
    {
      return std::nullopt;
    }
    StringRef name = callee->getName();
    if (!name.consume_front("_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE"))
    {
      return std::nullopt;
    }
    if (name == "D2Ev" || name == "D1Ev")
    {
      continue;
    }
    if (literal ||
        !(name == "C2IS3_EEPKcRKS3_" || name == "C1IS3_EEPKcRKS3_" || name == "C2EPKcRKS3_" || name == "C1EPKcRKS3_"))
    {
      return std::nullopt;
    }
    auto *global = dyn_cast<GlobalVariable>(call->getArgOperand(1));
    if (!global || !global->isConstant() || !global->hasDefinitiveInitializer())
    {
      return std::nullopt;
    }
    auto *data = dyn_cast<ConstantDataSequential>(global->getInitializer());
    if (!data || !data->isCString())
    {
      return std::nullopt;
    }
    literal = data->getAsCString();
  }
  return literal;
}

unsigned Rewriter::redirectCalls()
{
  SmallVector<std::pair<CallBase *, Op>> sites;
  for (User *user : d_newMap->users())
  {
    if (auto *call = dyn_cast<CallBase>(user))
    {
      if (Function *callee = call->getCalledFunction())
      {
        if (auto method = d_info.d_methods.find(callee->getName().str());
            method != d_info.d_methods.end() && call->arg_size() == 2 && call->getArgOperand(0) == d_newMap)
        {
          sites.push_back({call, method->second});
        }
      }
    }
  }

  for (auto [call, operation] : sites)
  {
    IRBuilder<> builder(call);
    Value *key = call->getArgOperand(1);
    Function *helperFunction = helper(operation, call->getType());
    SmallVector<Value *> arguments;
    if (d_info.d_elements.empty())
    {
    }
    else if (!stringKey())
    {
      arguments = {builder.CreateLoad(helperFunction->getArg(0)->getType(), key)};
    }
    else if (auto literal = literalKey(key, call))
    {
      arguments = {bytes(*literal), ConstantInt::get(d_int64Type, literal->size())};
    }
    else
    {
      arguments = {builder.CreateLoad(d_pointerType, key),
                   builder.CreateLoad(d_int64Type, builder.CreateConstInBoundsGEP1_64(d_int8Type, key, 8))};
    }
    CallBase *newCall;
    if (auto *invoke = dyn_cast<InvokeInst>(call))
    {
      newCall = builder.CreateInvoke(helperFunction, invoke->getNormalDest(), invoke->getUnwindDest(), arguments);
    }
    else
    {
      newCall = builder.CreateCall(helperFunction, arguments);
    }
    newCall->setDebugLoc(call->getDebugLoc());
    call->replaceAllUsesWith(newCall);
    call->eraseFromParent();
  }
  return sites.size();
}

} // namespace cmf
