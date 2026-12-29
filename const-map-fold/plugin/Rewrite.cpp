// IR half: runs before the optimiser. For every map proved constant it
//   1. builds the finished red-black tree as constant data,
//   2. removes the run-time construction and destruction,
//   3. redirects at/find/count/contains to a generated switch.
// LLVM's normal passes then fold constant keys and lower the switch.
#include <const-map-fold/plugin/ConstMapFoldPass.h>
#include <const-map-fold/plugin/MapInfo.h>
#include <const-map-fold/plugin/Rewriter.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#if __has_include(<llvm/Passes/PassPlugin.h>)
#include <llvm/Passes/PassPlugin.h>
#endif
#include <llvm/Support/MathExtras.h>
#include <llvm/Support/raw_ostream.h>

using namespace llvm;

namespace {

constexpr unsigned headerOff = 8; // _M_header inside std::map
constexpr unsigned nodesOff = 48; // nodes follow the std::map object

} // namespace

namespace cmf {

Rewriter::Rewriter(Module &m, const MapInfo &info)
    : d_m(m), d_c(m.getContext()), d_info(info), d_i8(Type::getInt8Ty(d_c)), d_i32(Type::getInt32Ty(d_c)),
      d_i64(Type::getInt64Ty(d_c)), d_ptr(PointerType::getUnqual(d_c))
{
}

bool Rewriter::run()
{
  d_old = d_m.getNamedGlobal(d_info.d_name);
  if (!d_old || !d_old->hasInitializer() || d_m.getDataLayout().getTypeAllocSize(d_old->getValueType()) != 48 ||
      !(d_old->hasLocalLinkage() || d_old->hasExternalLinkage()))
  {
    return note("left alone: variable not found in the generated code");
  }
  if (!removeConstruction())
  {
    return note("left alone: construction code not recognised");
  }
  buildData();
  unsigned n = redirectCalls();
  return note("constant data for " + std::to_string(d_info.d_elems.size()) + " elements, " + std::to_string(n) +
              " lookups rewritten");
}

bool Rewriter::note(const std::string &s)
{
  if (cmf::report)
  {
    errs() << "const-map-fold: " << d_info.d_name << ": " << s << "\n";
  }
  return true;
}

bool Rewriter::removeConstruction()
{
  Function *ctor = nullptr;
  for (User *u : d_old->users())
  {
    if (auto *cb = dyn_cast<CallBase>(u))
    {
      if (Function *f = cb->getCalledFunction(); f && cb->arg_size() && cb->getArgOperand(0) == d_old &&
                                                 f->getName().starts_with("_ZNSt3map") &&
                                                 (f->getName().contains("EEC2E") || f->getName().contains("EEC1E")))
      {
        if (ctor)
        {
          return false;
        }
        ctor = cb->getFunction();
      }
    }
  }
  if (!ctor)
  {
    return false;
  }
  if (!d_info.d_staticLocal)
  {
    if (!ctor->getName().starts_with("__cxx_global_var_init"))
    {
      return false;
    }
    GlobalValue::LinkageTypes l = ctor->getLinkage();
    ctor->deleteBody();
    ctor->setLinkage(l);
    ctor->setPersonalityFn(nullptr);
    ReturnInst::Create(d_c, BasicBlock::Create(d_c, "", ctor));
    return true;
  }
  // Function-local static: pretend the guard always says "done".
  GlobalVariable *guard = d_m.getNamedGlobal("_ZGV" + d_info.d_name.substr(2));
  if (!guard)
  {
    return false;
  }
  SmallVector<LoadInst *, 2> loads;
  for (User *u : guard->users())
  {
    if (auto *l = dyn_cast<LoadInst>(u); l && l->getFunction() == ctor)
    {
      loads.push_back(l);
    }
  }
  if (loads.empty())
  {
    return false;
  }
  for (LoadInst *l : loads)
  {
    l->replaceAllUsesWith(ConstantInt::get(l->getType(), 1));
    l->eraseFromParent();
  }
  return true;
}

Constant *Rewriter::at(GlobalVariable *g, uint64_t off)
{
  return ConstantExpr::getInBoundsGetElementPtr(d_i8, g, ConstantInt::get(d_i64, off));
}

Constant *Rewriter::header() { return at(d_map, headerOff); }

Constant *Rewriter::node(int i)
{
  return i < 0 ? static_cast<Constant *>(ConstantPointerNull::get(d_ptr))
               : at(d_map, nodesOff + uint64_t(i) * d_info.d_nodeSize);
}

Constant *Rewriter::bytes(StringRef s)
{
  auto *init = ConstantDataArray::getString(d_c, s, /*AddNull=*/true);
  auto *g = new GlobalVariable(d_m, init->getType(), true, GlobalValue::PrivateLinkage, init, "cmf.str");
  g->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  g->setAlignment(Align(1));
  return g;
}

void Rewriter::emit(const Component &v, uint64_t off, SmallVectorImpl<Constant *> &out)
{
  switch (v.d_k)
  {
  case Kind::Int: out.push_back(ConstantInt::get(IntegerType::get(d_c, v.d_bits), v.d_int)); break;
  case Kind::Float: out.push_back(ConstantFP::get(d_c, APFloat(APFloat::IEEEsingle(), APInt(32, v.d_int)))); break;
  case Kind::Double: out.push_back(ConstantFP::get(d_c, APFloat(APFloat::IEEEdouble(), APInt(64, v.d_int)))); break;
  case Kind::NullPtr: out.push_back(ConstantPointerNull::get(d_ptr)); break;
  case Kind::CStr: // d_str holds the literal without its final NUL
    out.push_back(bytes(v.d_str));
    break;
  case Kind::StdString: {
    size_t len = v.d_str.size();
    if (len <= 15)
    {
      std::string buf = v.d_str;
      buf.resize(16, '\0');
      out.push_back(at(d_map, off + 16));
      out.push_back(ConstantInt::get(d_i64, len));
      out.push_back(ConstantDataArray::getString(d_c, buf, false));
    }
    else
    {
      out.push_back(bytes(v.d_str));
      out.push_back(ConstantInt::get(d_i64, len)); // size
      out.push_back(ConstantInt::get(d_i64, len)); // capacity
      out.push_back(ConstantInt::get(d_i64, 0));
    }
    break;
  }
  }
}

void Rewriter::pad(uint64_t &at, uint64_t to, SmallVectorImpl<Constant *> &out)
{
  if (to > at)
  {
    out.push_back(Constant::getNullValue(ArrayType::get(d_i8, to - at)));
  }
  at = to;
}

int Rewriter::link(std::vector<Links> &t, int lo, int hi, int parent, unsigned depth)
{
  if (lo >= hi)
  {
    return -1;
  }
  int mid = lo + (hi - lo) / 2;
  t[mid].d_parent = parent;
  t[mid].d_depth = depth;
  t[mid].d_left = link(t, lo, mid, mid, depth + 1);
  t[mid].d_right = link(t, mid + 1, hi, mid, depth + 1);
  return mid;
}

void Rewriter::buildData()
{
  int n = d_info.d_elems.size();
  Type *pad4 = ArrayType::get(d_i8, 4);
  // Stand-in while the initialiser, which points into itself, is built.
  auto *tmpTy = ArrayType::get(d_i8, nodesOff + uint64_t(n) * d_info.d_nodeSize);
  d_map = new GlobalVariable(d_m, tmpTy, true, GlobalValue::InternalLinkage, Constant::getNullValue(tmpTy), "");

  std::vector<Links> t(n);
  int root = link(t, 0, n, -1, 0);
  unsigned deepest = 0;
  for (const Links &l : t)
  {
    deepest = std::max(deepest, l.d_depth);
  }
  // Red-black colouring: only an incomplete last level is red, so a copy of
  // the map can be modified safely.
  bool lastFull = isPowerOf2_64(uint64_t(n) + 1);

  // comparator+pad, colour, pad, parent, leftmost, rightmost, count
  SmallVector<Constant *> all = {ConstantStruct::getAnon(
      d_c,
      {ConstantInt::get(d_i64, 0), ConstantInt::get(d_i32, 0), Constant::getNullValue(pad4), node(root),
       n ? node(0) : header(), n ? node(n - 1) : header(), ConstantInt::get(d_i64, n)},
      /*Packed=*/true)};
  for (int i = 0; i < n; ++i)
  {
    const Links &l = t[i];
    uint64_t base = nodesOff + uint64_t(i) * d_info.d_nodeSize;
    bool red = l.d_depth == deepest && !lastFull;
    SmallVector<Constant *> f = {ConstantInt::get(d_i32, red ? 0 : 1), Constant::getNullValue(pad4),
                                 l.d_parent < 0 ? header() : node(l.d_parent), node(l.d_left), node(l.d_right)};
    uint64_t pos = 32;
    pad(pos, d_info.d_keyOff, f);
    emit(d_info.d_elems[i].first, base + pos, f);
    pos += d_info.d_keySize;
    pad(pos, d_info.d_valOff, f);
    emit(d_info.d_elems[i].second, base + pos, f);
    pos += d_info.d_valSize;
    pad(pos, d_info.d_nodeSize, f);
    all.push_back(ConstantStruct::getAnon(d_c, f, /*Packed=*/true));
  }
  Constant *init = ConstantStruct::getAnon(d_c, all, /*Packed=*/true);
  auto *real = new GlobalVariable(d_m, init->getType(), /*isConstant=*/true, d_old->getLinkage(), nullptr, "", d_old);
  real->setInitializer(init);
  real->setAlignment(Align(8));
  real->setDSOLocal(d_old->isDSOLocal());
  real->setVisibility(d_old->getVisibility());
  real->copyMetadata(d_old, 0);
  d_map->replaceAllUsesWith(real);
  d_map->eraseFromParent();
  d_map = real;
  d_old->replaceAllUsesWith(d_map);
  d_map->takeName(d_old);
  d_old->eraseFromParent();
}

Function *Rewriter::index()
{
  if (d_index)
  {
    return d_index;
  }
  SmallVector<Type *> params;
  if (stringKey())
  {
    params = {d_ptr, d_i64};
  }
  else
  {
    params = {IntegerType::get(d_c, d_info.d_elems[0].first.d_bits)};
  }
  d_index = Function::Create(FunctionType::get(d_i64, params, false), GlobalValue::InternalLinkage,
                             d_info.d_name + ".index", d_m);
  d_index->addFnAttr(Attribute::AlwaysInline);
  d_index->addFnAttr(Attribute::NoUnwind);
  auto *entry = BasicBlock::Create(d_c, "", d_index);
  auto *miss = BasicBlock::Create(d_c, "miss", d_index);
  ReturnInst::Create(d_c, ConstantInt::getSigned(d_i64, -1), miss);
  IRBuilder<> b(entry);
  if (!stringKey())
  {
    auto *ty = cast<IntegerType>(params[0]);
    if (sparse() && hashLookup(b, miss))
    {
      return d_index;
    }
    auto *s = b.CreateSwitch(d_index->getArg(0), miss, d_info.d_elems.size());
    for (size_t i = 0; i < d_info.d_elems.size(); ++i)
    {
      s->addCase(ConstantInt::get(ty, d_info.d_elems[i].first.d_int), found(i));
    }
    return d_index;
  }
  std::map<size_t, std::vector<size_t>> byLen;
  for (size_t i = 0; i < d_info.d_elems.size(); ++i)
  {
    byLen[d_info.d_elems[i].first.d_str.size()].push_back(i);
  }
  auto *s = b.CreateSwitch(d_index->getArg(1), miss, byLen.size());
  for (auto &[len, ids] : byLen)
  {
    s->addCase(ConstantInt::get(cast<IntegerType>(d_i64), len), matchBytes(ids, len, 0, miss));
  }
  return d_index;
}

bool Rewriter::sparse() const
{
  size_t n = d_info.d_elems.size();
  if (n < 6)
  {
    return false;
  }
  uint64_t lo = UINT64_MAX, hi = 0; // spread, allowing for signed keys
  uint64_t sLo = UINT64_MAX, sHi = 0, flip = 1ull << (d_info.d_elems[0].first.d_bits - 1);
  for (auto &e : d_info.d_elems)
  {
    lo = std::min(lo, e.first.d_int);
    hi = std::max(hi, e.first.d_int);
    sLo = std::min(sLo, e.first.d_int ^ flip);
    sHi = std::max(sHi, e.first.d_int ^ flip);
  }
  return std::min(hi - lo, sHi - sLo) / 2 > n;
}

bool Rewriter::hashLookup(IRBuilder<> &b, BasicBlock *miss)
{
  constexpr uint64_t m1 = 0x9E3779B97F4A7C15ull, m2 = 0xC2B2AE3D27D4EB4Full;
  size_t n = d_info.d_elems.size();
  unsigned slotBits = Log2_64_Ceil(n + n / 4), bucketBits = std::max(1u, Log2_64_Ceil(n) - 1);
  std::vector<std::vector<uint32_t>> buckets(size_t(1) << bucketBits);
  for (size_t i = 0; i < n; ++i)
  {
    buckets[d_info.d_elems[i].first.d_int * m2 >> (64 - bucketBits)].push_back(i);
  }
  std::vector<uint32_t> order(buckets.size());
  for (size_t i = 0; i < order.size(); ++i)
  {
    order[i] = i;
  }
  std::stable_sort(order.begin(), order.end(),
                   [&](uint32_t a, uint32_t c) { return buckets[a].size() > buckets[c].size(); });
  std::vector<bool> used(size_t(1) << slotBits);
  std::vector<uint32_t> slots(used.size(), 0); // unused slots name element 0
  std::vector<uint16_t> shift(buckets.size(), 0);
  for (uint32_t bk : order)
  {
    if (buckets[bk].empty())
    {
      break;
    }
    bool placed = false;
    for (uint32_t d = 0; d < 65536 && !placed; ++d)
    {
      SmallVector<uint64_t, 8> candidate;
      for (uint32_t i : buckets[bk])
      {
        uint64_t k = d_info.d_elems[i].first.d_int;
        uint64_t slot = (k * m1 + d * (k * m2)) >> (64 - slotBits);
        if (used[slot] || is_contained(candidate, slot))
        {
          break;
        }
        candidate.push_back(slot);
      }
      if (candidate.size() != buckets[bk].size())
      {
        continue;
      }
      for (size_t j = 0; j < candidate.size(); ++j)
      {
        used[candidate[j]] = true;
        slots[candidate[j]] = buckets[bk][j];
      }
      shift[bk] = d;
      placed = true;
    }
    if (!placed)
    {
      return false; // fall back to the switch
    }
  }
  auto table = [&](Constant *init, const char *name) {
    auto *g = new GlobalVariable(d_m, init->getType(), true, GlobalValue::InternalLinkage, init, d_info.d_name + name);
    g->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
    return g;
  };
  auto *shiftG = table(ConstantDataArray::get(d_c, shift), ".shift");
  auto *slotG = table(ConstantDataArray::get(d_c, slots), ".slots");
  Value *key = d_index->getArg(0);
  Value *k = b.CreateZExt(key, d_i64);
  Value *h2 = b.CreateMul(k, ConstantInt::get(d_i64, m2));
  Value *d =
      b.CreateLoad(b.getInt16Ty(), b.CreateInBoundsGEP(b.getInt16Ty(), shiftG, b.CreateLShr(h2, 64 - bucketBits)));
  Value *h = b.CreateAdd(b.CreateMul(k, ConstantInt::get(d_i64, m1)), b.CreateMul(b.CreateZExt(d, d_i64), h2));
  Value *pos =
      b.CreateZExt(b.CreateLoad(d_i32, b.CreateInBoundsGEP(d_i32, slotG, b.CreateLShr(h, 64 - slotBits))), d_i64);
  Value *off = b.CreateNUWAdd(b.CreateNUWMul(pos, ConstantInt::get(d_i64, d_info.d_nodeSize)),
                              ConstantInt::get(d_i64, nodesOff + d_info.d_keyOff));
  Value *found = b.CreateLoad(key->getType(), b.CreateInBoundsGEP(d_i8, d_map, off));
  auto *hit = BasicBlock::Create(d_c, "hit", d_index);
  b.CreateCondBr(b.CreateICmpEQ(found, key), hit, miss);
  ReturnInst::Create(d_c, pos, hit);
  return true;
}

BasicBlock *Rewriter::found(size_t i)
{
  auto *bb = BasicBlock::Create(d_c, "", d_index);
  ReturnInst::Create(d_c, ConstantInt::get(d_i64, i), bb);
  return bb;
}

BasicBlock *Rewriter::matchBytes(const std::vector<size_t> &ids, size_t len, size_t off, BasicBlock *miss)
{
  if (off >= len)
  {
    return found(ids.front());
  }
  unsigned w = std::min<uint64_t>(8, bit_floor(uint64_t(len)));
  size_t p = std::min<size_t>(off, len - w);
  std::map<uint64_t, std::vector<size_t>> groups;
  for (size_t i : ids)
  {
    uint64_t v = 0;
    for (unsigned j = 0; j < w; ++j)
    {
      v |= uint64_t(uint8_t(d_info.d_elems[i].first.d_str[p + j])) << (8 * j);
    }
    groups[v].push_back(i);
  }
  auto *bb = BasicBlock::Create(d_c, "", d_index);
  IRBuilder<> b(bb);
  auto *ty = IntegerType::get(d_c, w * 8);
  Value *chunk = b.CreateAlignedLoad(ty, b.CreateConstInBoundsGEP1_64(d_i8, d_index->getArg(0), p), Align(1));
  auto *s = b.CreateSwitch(chunk, miss, groups.size());
  for (auto &[v, g] : groups)
  {
    s->addCase(ConstantInt::get(ty, v), matchBytes(g, len, p + w, miss));
  }
  return bb;
}

Value *Rewriter::result(IRBuilder<> &b, Op o, Value *pos, Type *retTy)
{
  if (o == Op::Count || o == Op::Contains)
  {
    return ConstantInt::get(retTy, 1);
  }
  Value *off = b.CreateNUWMul(pos, ConstantInt::get(d_i64, d_info.d_nodeSize));
  off = b.CreateNUWAdd(off, ConstantInt::get(d_i64, nodesOff + (o == Op::At ? d_info.d_valOff : 0)));
  return b.CreateGEP(d_i8, d_map, off, "", GEPNoWrapFlags::inBounds() | GEPNoWrapFlags::noUnsignedWrap());
}

Function *Rewriter::helper(Op o, Type *retTy)
{
  Function *&f = d_helpers[o];
  if (f)
  {
    return f;
  }
  static const char *suffix[] = {".at", ".find", ".count", ".contains"};
  bool empty = d_info.d_elems.empty();
  SmallVector<Type *> params;
  if (!empty)
  {
    params.assign(index()->getFunctionType()->param_begin(), index()->getFunctionType()->param_end());
  }
  f = Function::Create(FunctionType::get(retTy, params, false), GlobalValue::InternalLinkage,
                       d_info.d_name + suffix[int(o)], d_m);
  f->addFnAttr(Attribute::InlineHint);
  auto *entry = BasicBlock::Create(d_c, "", f);
  auto *miss = BasicBlock::Create(d_c, "miss", f);
  IRBuilder<> b(entry);
  if (empty)
  {
    b.CreateBr(miss);
  }
  else
  {
    auto *hit = BasicBlock::Create(d_c, "hit", f);
    SmallVector<Value *> args;
    for (Argument &a : f->args())
    {
      args.push_back(&a);
    }
    Value *pos = b.CreateCall(index(), args);
    b.CreateCondBr(b.CreateICmpSLT(pos, ConstantInt::get(d_i64, 0)), miss, hit);
    b.SetInsertPoint(hit);
    b.CreateRet(result(b, o, pos, retTy));
  }
  b.SetInsertPoint(miss);
  if (o == Op::At)
  {
    FunctionCallee throwFunction =
        d_m.getOrInsertFunction("_ZSt20__throw_out_of_rangePKc", Type::getVoidTy(d_c), d_ptr);
    b.CreateCall(throwFunction, {bytes("map::at")})->setDoesNotReturn();
    b.CreateUnreachable();
  }
  else if (o == Op::Find)
  {
    b.CreateRet(header());
  }
  else
  {
    b.CreateRet(ConstantInt::get(retTy, 0));
  }
  return f;
}

std::optional<StringRef> Rewriter::literalKey(Value *key, CallBase *lookup)
{
  auto *a = dyn_cast<AllocaInst>(key);
  if (!a)
  {
    return std::nullopt;
  }
  std::optional<StringRef> lit;
  for (User *u : a->users())
  {
    auto *cb = dyn_cast<CallBase>(u);
    if (!cb)
    {
      return std::nullopt;
    }
    if (cb == lookup || cb->isLifetimeStartOrEnd())
    {
      continue;
    }
    Function *f = cb->getCalledFunction();
    if (!f || cb->getArgOperand(0) != a)
    {
      return std::nullopt;
    }
    StringRef n = f->getName();
    if (!n.consume_front("_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE"))
    {
      return std::nullopt;
    }
    if (n == "D2Ev" || n == "D1Ev")
    {
      continue;
    }
    if (lit || !(n == "C2IS3_EEPKcRKS3_" || n == "C1IS3_EEPKcRKS3_" || n == "C2EPKcRKS3_" || n == "C1EPKcRKS3_"))
    {
      return std::nullopt;
    }
    auto *g = dyn_cast<GlobalVariable>(cb->getArgOperand(1));
    if (!g || !g->isConstant() || !g->hasDefinitiveInitializer())
    {
      return std::nullopt;
    }
    auto *d = dyn_cast<ConstantDataSequential>(g->getInitializer());
    if (!d || !d->isCString())
    {
      return std::nullopt;
    }
    lit = d->getAsCString();
  }
  return lit;
}

unsigned Rewriter::redirectCalls()
{
  SmallVector<std::pair<CallBase *, Op>> sites;
  for (User *u : d_map->users())
  {
    if (auto *cb = dyn_cast<CallBase>(u))
    {
      if (Function *f = cb->getCalledFunction())
      {
        if (auto it = d_info.d_methods.find(f->getName().str());
            it != d_info.d_methods.end() && cb->arg_size() == 2 && cb->getArgOperand(0) == d_map)
        {
          sites.push_back({cb, it->second});
        }
      }
    }
  }

  for (auto [cb, o] : sites)
  {
    IRBuilder<> b(cb);
    Value *key = cb->getArgOperand(1);
    Function *f = helper(o, cb->getType());
    SmallVector<Value *> args;
    if (d_info.d_elems.empty())
    {
    }
    else if (!stringKey())
    {
      args = {b.CreateLoad(f->getArg(0)->getType(), key)};
    }
    else if (auto lit = literalKey(key, cb))
    {
      args = {bytes(*lit), ConstantInt::get(d_i64, lit->size())};
    }
    else
    {
      args = {b.CreateLoad(d_ptr, key), b.CreateLoad(d_i64, b.CreateConstInBoundsGEP1_64(d_i8, key, 8))};
    }
    CallBase *newCall;
    if (auto *ii = dyn_cast<InvokeInst>(cb))
    {
      newCall = b.CreateInvoke(f, ii->getNormalDest(), ii->getUnwindDest(), args);
    }
    else
    {
      newCall = b.CreateCall(f, args);
    }
    newCall->setDebugLoc(cb->getDebugLoc());
    cb->replaceAllUsesWith(newCall);
    cb->eraseFromParent();
  }
  return sites.size();
}

PreservedAnalyses ConstMapFoldPass::run(Module &m, ModuleAnalysisManager &)
{
  if (cmf::folds.empty())
  {
    return PreservedAnalyses::all();
  }
  for (const MapInfo &info : cmf::folds)
  {
    Rewriter(m, info).run();
  }
  cmf::folds.clear();
  return PreservedAnalyses::none();
}

} // namespace cmf

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo()
{
  return {LLVM_PLUGIN_API_VERSION, "ConstMapFold", "0.1", [](PassBuilder &pb) {
            pb.registerPipelineStartEPCallback(
                [](ModulePassManager &mpm, OptimizationLevel) { mpm.addPass(cmf::ConstMapFoldPass()); });
          }};
}
