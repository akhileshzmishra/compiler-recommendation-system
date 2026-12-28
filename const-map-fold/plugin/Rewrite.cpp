// IR half: runs before the optimiser. For every map proved constant it
//   1. builds the finished red-black tree as constant data,
//   2. removes the run-time construction and destruction,
//   3. redirects at/find/count/contains to a generated switch.
// LLVM's normal passes then fold constant keys and lower the switch.
#include "MapInfo.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Passes/PassBuilder.h"
#if __has_include("llvm/Passes/PassPlugin.h")
#include "llvm/Passes/PassPlugin.h"
#endif
#include "llvm/Support/MathExtras.h"
#include "llvm/Support/raw_ostream.h"

using namespace llvm;
using cmf::Component;
using cmf::Kind;
using cmf::MapInfo;
using cmf::Op;

namespace {

constexpr unsigned HeaderOff = 8; // _M_header inside std::map
constexpr unsigned NodesOff = 48; // nodes follow the std::map object

class Rewriter {
public:
  Rewriter(Module &M, const MapInfo &Info)
      : M(M), C(M.getContext()), Info(Info), I8(Type::getInt8Ty(C)),
        I32(Type::getInt32Ty(C)), I64(Type::getInt64Ty(C)),
        Ptr(PointerType::getUnqual(C)) {}

  bool run() {
    Old = M.getNamedGlobal(Info.Name);
    if (!Old || !Old->hasInitializer() ||
        M.getDataLayout().getTypeAllocSize(Old->getValueType()) != 48 ||
        !(Old->hasLocalLinkage() || Old->hasExternalLinkage()))
      return note("left alone: variable not found in the generated code");
    if (!removeConstruction())
      return note("left alone: construction code not recognised");
    buildData();
    unsigned N = redirectCalls();
    return note("constant data for " + std::to_string(Info.Elems.size()) +
                " elements, " + std::to_string(N) + " lookups rewritten");
  }

private:
  Module &M;
  LLVMContext &C;
  const MapInfo &Info;
  Type *I8, *I32, *I64;
  PointerType *Ptr;
  GlobalVariable *Old = nullptr, *Map = nullptr;
  Function *Index = nullptr;
  std::map<Op, Function *> Helpers;

  bool note(const std::string &S) {
    if (cmf::Report)
      errs() << "const-map-fold: " << Info.Name << ": " << S << "\n";
    return true;
  }

  // ------------------------------------------------------ construction code

  bool removeConstruction() {
    Function *Ctor = nullptr;
    for (User *U : Old->users())
      if (auto *CB = dyn_cast<CallBase>(U))
        if (Function *F = CB->getCalledFunction();
            F && CB->arg_size() && CB->getArgOperand(0) == Old &&
            F->getName().starts_with("_ZNSt3map") &&
            (F->getName().contains("EEC2E") || F->getName().contains("EEC1E"))) {
          if (Ctor)
            return false;
          Ctor = CB->getFunction();
        }
    if (!Ctor)
      return false;
    if (!Info.StaticLocal) {
      if (!Ctor->getName().starts_with("__cxx_global_var_init"))
        return false;
      GlobalValue::LinkageTypes L = Ctor->getLinkage();
      Ctor->deleteBody();
      Ctor->setLinkage(L);
      Ctor->setPersonalityFn(nullptr);
      ReturnInst::Create(C, BasicBlock::Create(C, "", Ctor));
      return true;
    }
    // Function-local static: pretend the guard always says "done".
    GlobalVariable *Guard = M.getNamedGlobal("_ZGV" + Info.Name.substr(2));
    if (!Guard)
      return false;
    SmallVector<LoadInst *, 2> Loads;
    for (User *U : Guard->users())
      if (auto *L = dyn_cast<LoadInst>(U); L && L->getFunction() == Ctor)
        Loads.push_back(L);
    if (Loads.empty())
      return false;
    for (LoadInst *L : Loads) {
      L->replaceAllUsesWith(ConstantInt::get(L->getType(), 1));
      L->eraseFromParent();
    }
    return true;
  }

  // ---------------------------------------------------------- constant data

  Constant *at(GlobalVariable *G, uint64_t Off) {
    return ConstantExpr::getInBoundsGetElementPtr(I8, G,
                                                  ConstantInt::get(I64, Off));
  }
  Constant *header() { return at(Map, HeaderOff); }
  Constant *node(int I) {
    return I < 0 ? static_cast<Constant *>(ConstantPointerNull::get(Ptr))
                 : at(Map, NodesOff + uint64_t(I) * Info.NodeSize);
  }
  Constant *bytes(StringRef S) {
    auto *Init = ConstantDataArray::getString(C, S, /*AddNull=*/true);
    auto *G = new GlobalVariable(M, Init->getType(), true,
                                 GlobalValue::PrivateLinkage, Init, "cmf.str");
    G->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
    G->setAlignment(Align(1));
    return G;
  }

  // Fields of the component placed at node offset Off.
  void emit(const Component &V, uint64_t Off, SmallVectorImpl<Constant *> &Out) {
    switch (V.K) {
    case Kind::Int:
      Out.push_back(ConstantInt::get(IntegerType::get(C, V.Bits), V.Int));
      break;
    case Kind::Float:
      Out.push_back(ConstantFP::get(
          C, APFloat(APFloat::IEEEsingle(), APInt(32, V.Int))));
      break;
    case Kind::Double:
      Out.push_back(ConstantFP::get(
          C, APFloat(APFloat::IEEEdouble(), APInt(64, V.Int))));
      break;
    case Kind::NullPtr:
      Out.push_back(ConstantPointerNull::get(Ptr));
      break;
    case Kind::CStr: // Str holds the literal without its final NUL
      Out.push_back(bytes(V.Str));
      break;
    case Kind::StdString: {
      size_t Len = V.Str.size();
      if (Len <= 15) {
        std::string Buf = V.Str;
        Buf.resize(16, '\0');
        Out.push_back(at(Map, Off + 16));
        Out.push_back(ConstantInt::get(I64, Len));
        Out.push_back(ConstantDataArray::getString(C, Buf, false));
      } else {
        Out.push_back(bytes(V.Str));
        Out.push_back(ConstantInt::get(I64, Len)); // size
        Out.push_back(ConstantInt::get(I64, Len)); // capacity
        Out.push_back(ConstantInt::get(I64, 0));
      }
      break;
    }
    }
  }

  void pad(uint64_t &At, uint64_t To, SmallVectorImpl<Constant *> &Out) {
    if (To > At)
      Out.push_back(Constant::getNullValue(ArrayType::get(I8, To - At)));
    At = To;
  }

  struct Links { int Parent = -1, Left = -1, Right = -1; unsigned Depth = 0; };

  // Balanced tree over [Lo, Hi). Leaf depths differ by at most one.
  int link(std::vector<Links> &T, int Lo, int Hi, int Parent, unsigned Depth) {
    if (Lo >= Hi)
      return -1;
    int Mid = Lo + (Hi - Lo) / 2;
    T[Mid].Parent = Parent;
    T[Mid].Depth = Depth;
    T[Mid].Left = link(T, Lo, Mid, Mid, Depth + 1);
    T[Mid].Right = link(T, Mid + 1, Hi, Mid, Depth + 1);
    return Mid;
  }

  // One constant holds the std::map object followed by its nodes. Keeping them
  // together lets LLVM prove that a node is never equal to end().
  void buildData() {
    int N = Info.Elems.size();
    Type *Pad4 = ArrayType::get(I8, 4);
    // Stand-in while the initialiser, which points into itself, is built.
    auto *TmpTy = ArrayType::get(I8, NodesOff + uint64_t(N) * Info.NodeSize);
    Map = new GlobalVariable(M, TmpTy, true, GlobalValue::InternalLinkage,
                             Constant::getNullValue(TmpTy), "");

    std::vector<Links> T(N);
    int Root = link(T, 0, N, -1, 0);
    unsigned Deepest = 0;
    for (const Links &L : T)
      Deepest = std::max(Deepest, L.Depth);
    // Red-black colouring: only an incomplete last level is red, so a copy of
    // the map can be modified safely.
    bool LastFull = isPowerOf2_64(uint64_t(N) + 1);

    // comparator+pad, colour, pad, parent, leftmost, rightmost, count
    SmallVector<Constant *> All = {
        ConstantStruct::getAnon(
            C,
            {ConstantInt::get(I64, 0), ConstantInt::get(I32, 0),
             Constant::getNullValue(Pad4), node(Root),
             N ? node(0) : header(), N ? node(N - 1) : header(),
             ConstantInt::get(I64, N)},
            /*Packed=*/true)};
    for (int I = 0; I < N; ++I) {
      const Links &L = T[I];
      uint64_t Base = NodesOff + uint64_t(I) * Info.NodeSize;
      bool Red = L.Depth == Deepest && !LastFull;
      SmallVector<Constant *> F = {
          ConstantInt::get(I32, Red ? 0 : 1), Constant::getNullValue(Pad4),
          L.Parent < 0 ? header() : node(L.Parent), node(L.Left),
          node(L.Right)};
      uint64_t Pos = 32;
      pad(Pos, Info.KeyOff, F);
      emit(Info.Elems[I].first, Base + Pos, F);
      Pos += Info.KeySize;
      pad(Pos, Info.ValOff, F);
      emit(Info.Elems[I].second, Base + Pos, F);
      Pos += Info.ValSize;
      pad(Pos, Info.NodeSize, F);
      All.push_back(ConstantStruct::getAnon(C, F, /*Packed=*/true));
    }
    Constant *Init = ConstantStruct::getAnon(C, All, /*Packed=*/true);
    auto *Real = new GlobalVariable(M, Init->getType(), /*isConstant=*/true,
                                    Old->getLinkage(), nullptr, "", Old);
    Real->setInitializer(Init);
    Real->setAlignment(Align(8));
    Real->setDSOLocal(Old->isDSOLocal());
    Real->setVisibility(Old->getVisibility());
    Real->copyMetadata(Old, 0);
    Map->replaceAllUsesWith(Real);
    Map->eraseFromParent();
    Map = Real;
    Old->replaceAllUsesWith(Map);
    Map->takeName(Old);
    Old->eraseFromParent();
  }

  // --------------------------------------------------------------- lookups

  bool stringKey() const {
    return !Info.Elems.empty() && Info.Elems[0].first.K == Kind::StdString;
  }

  // index(key) -> element number, or -1.
  Function *index() {
    if (Index)
      return Index;
    SmallVector<Type *> Params;
    if (stringKey())
      Params = {Ptr, I64};
    else
      Params = {IntegerType::get(C, Info.Elems[0].first.Bits)};
    Index = Function::Create(FunctionType::get(I64, Params, false),
                             GlobalValue::InternalLinkage,
                             Info.Name + ".index", M);
    Index->addFnAttr(Attribute::AlwaysInline);
    Index->addFnAttr(Attribute::NoUnwind);
    auto *Entry = BasicBlock::Create(C, "", Index);
    auto *Miss = BasicBlock::Create(C, "miss", Index);
    ReturnInst::Create(C, ConstantInt::getSigned(I64, -1), Miss);
    IRBuilder<> B(Entry);
    if (!stringKey()) {
      auto *Ty = cast<IntegerType>(Params[0]);
      if (sparse() && hashLookup(B, Miss))
        return Index;
      auto *S = B.CreateSwitch(Index->getArg(0), Miss, Info.Elems.size());
      for (size_t I = 0; I < Info.Elems.size(); ++I)
        S->addCase(ConstantInt::get(Ty, Info.Elems[I].first.Int), found(I));
      return Index;
    }
    std::map<size_t, std::vector<size_t>> ByLen;
    for (size_t I = 0; I < Info.Elems.size(); ++I)
      ByLen[Info.Elems[I].first.Str.size()].push_back(I);
    auto *S = B.CreateSwitch(Index->getArg(1), Miss, ByLen.size());
    for (auto &[Len, Ids] : ByLen)
      S->addCase(ConstantInt::get(cast<IntegerType>(I64), Len),
                 matchBytes(Ids, Len, 0, Miss));
    return Index;
  }

  // LLVM turns a dense switch into a table but a sparse one into a chain of
  // compares, which is no faster than the tree. Those get a hash table.
  bool sparse() const {
    size_t N = Info.Elems.size();
    if (N < 6)
      return false;
    uint64_t Lo = UINT64_MAX, Hi = 0; // spread, allowing for signed keys
    uint64_t SLo = UINT64_MAX, SHi = 0, Flip = 1ull << (Info.Elems[0].first.Bits - 1);
    for (auto &E : Info.Elems) {
      Lo = std::min(Lo, E.first.Int);
      Hi = std::max(Hi, E.first.Int);
      SLo = std::min(SLo, E.first.Int ^ Flip);
      SHi = std::max(SHi, E.first.Int ^ Flip);
    }
    return std::min(Hi - Lo, SHi - SLo) / 2 > N;
  }

  // Collision-free hash (hash and displace), found at compile time:
  //   slot = (key*M1 + shift[key*M2 >> S2] * (key*M2)) >> S1
  // The slot gives the only element that could match; compare its key.
  bool hashLookup(IRBuilder<> &B, BasicBlock *Miss) {
    constexpr uint64_t M1 = 0x9E3779B97F4A7C15ull, M2 = 0xC2B2AE3D27D4EB4Full;
    size_t N = Info.Elems.size();
    unsigned SlotBits = Log2_64_Ceil(N + N / 4), BucketBits = std::max(1u, Log2_64_Ceil(N) - 1);
    std::vector<std::vector<uint32_t>> Buckets(size_t(1) << BucketBits);
    for (size_t I = 0; I < N; ++I)
      Buckets[Info.Elems[I].first.Int * M2 >> (64 - BucketBits)].push_back(I);
    std::vector<uint32_t> Order(Buckets.size());
    for (size_t I = 0; I < Order.size(); ++I)
      Order[I] = I;
    std::stable_sort(Order.begin(), Order.end(), [&](uint32_t A, uint32_t C) {
      return Buckets[A].size() > Buckets[C].size();
    });
    std::vector<bool> Used(size_t(1) << SlotBits);
    std::vector<uint32_t> Slots(Used.size(), 0); // unused slots name element 0
    std::vector<uint16_t> Shift(Buckets.size(), 0);
    for (uint32_t Bk : Order) {
      if (Buckets[Bk].empty())
        break;
      bool Placed = false;
      for (uint32_t D = 0; D < 65536 && !Placed; ++D) {
        SmallVector<uint64_t, 8> Try;
        for (uint32_t I : Buckets[Bk]) {
          uint64_t K = Info.Elems[I].first.Int;
          uint64_t Slot = (K * M1 + D * (K * M2)) >> (64 - SlotBits);
          if (Used[Slot] || is_contained(Try, Slot))
            break;
          Try.push_back(Slot);
        }
        if (Try.size() != Buckets[Bk].size())
          continue;
        for (size_t J = 0; J < Try.size(); ++J) {
          Used[Try[J]] = true;
          Slots[Try[J]] = Buckets[Bk][J];
        }
        Shift[Bk] = D;
        Placed = true;
      }
      if (!Placed)
        return false; // fall back to the switch
    }
    auto Table = [&](Constant *Init, const char *Name) {
      auto *G = new GlobalVariable(M, Init->getType(), true,
                                   GlobalValue::InternalLinkage, Init,
                                   Info.Name + Name);
      G->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
      return G;
    };
    auto *ShiftG = Table(ConstantDataArray::get(C, Shift), ".shift");
    auto *SlotG = Table(ConstantDataArray::get(C, Slots), ".slots");
    Value *Key = Index->getArg(0);
    Value *K = B.CreateZExt(Key, I64);
    Value *H2 = B.CreateMul(K, ConstantInt::get(I64, M2));
    Value *D = B.CreateLoad(
        B.getInt16Ty(), B.CreateInBoundsGEP(B.getInt16Ty(), ShiftG,
                                            B.CreateLShr(H2, 64 - BucketBits)));
    Value *H = B.CreateAdd(B.CreateMul(K, ConstantInt::get(I64, M1)),
                           B.CreateMul(B.CreateZExt(D, I64), H2));
    Value *Pos = B.CreateZExt(
        B.CreateLoad(I32, B.CreateInBoundsGEP(I32, SlotG,
                                              B.CreateLShr(H, 64 - SlotBits))),
        I64);
    Value *Off = B.CreateNUWAdd(
        B.CreateNUWMul(Pos, ConstantInt::get(I64, Info.NodeSize)),
        ConstantInt::get(I64, NodesOff + Info.KeyOff));
    Value *Found = B.CreateLoad(Key->getType(), B.CreateInBoundsGEP(I8, Map, Off));
    auto *Hit = BasicBlock::Create(C, "hit", Index);
    B.CreateCondBr(B.CreateICmpEQ(Found, Key), Hit, Miss);
    ReturnInst::Create(C, Pos, Hit);
    return true;
  }

  BasicBlock *found(size_t I) {
    auto *BB = BasicBlock::Create(C, "", Index);
    ReturnInst::Create(C, ConstantInt::get(I64, I), BB);
    return BB;
  }

  // All candidates have length Len and agree on the bytes before Off. Compare
  // one integer-sized chunk at a time; the last chunk may overlap.
  BasicBlock *matchBytes(const std::vector<size_t> &Ids, size_t Len, size_t Off,
                         BasicBlock *Miss) {
    if (Off >= Len)
      return found(Ids.front());
    unsigned W = std::min<uint64_t>(8, bit_floor(uint64_t(Len)));
    size_t P = std::min<size_t>(Off, Len - W);
    std::map<uint64_t, std::vector<size_t>> Groups;
    for (size_t I : Ids) {
      uint64_t V = 0;
      for (unsigned J = 0; J < W; ++J)
        V |= uint64_t(uint8_t(Info.Elems[I].first.Str[P + J])) << (8 * J);
      Groups[V].push_back(I);
    }
    auto *BB = BasicBlock::Create(C, "", Index);
    IRBuilder<> B(BB);
    auto *Ty = IntegerType::get(C, W * 8);
    Value *Chunk = B.CreateAlignedLoad(
        Ty, B.CreateConstInBoundsGEP1_64(I8, Index->getArg(0), P), Align(1));
    auto *S = B.CreateSwitch(Chunk, Miss, Groups.size());
    for (auto &[V, G] : Groups)
      S->addCase(ConstantInt::get(Ty, V), matchBytes(G, Len, P + W, Miss));
    return BB;
  }

  // Result of operation O once the position is known.
  Value *result(IRBuilder<> &B, Op O, Value *Pos, Type *RetTy) {
    if (O == Op::Count || O == Op::Contains)
      return ConstantInt::get(RetTy, 1);
    Value *Off = B.CreateNUWMul(Pos, ConstantInt::get(I64, Info.NodeSize));
    Off = B.CreateNUWAdd(
        Off, ConstantInt::get(I64, NodesOff + (O == Op::At ? Info.ValOff : 0)));
    return B.CreateGEP(I8, Map, Off, "",
                       GEPNoWrapFlags::inBounds() |
                           GEPNoWrapFlags::noUnsignedWrap());
  }

  Function *helper(Op O, Type *RetTy) {
    Function *&F = Helpers[O];
    if (F)
      return F;
    static const char *Suffix[] = {".at", ".find", ".count", ".contains"};
    bool Empty = Info.Elems.empty();
    SmallVector<Type *> Params;
    if (!Empty)
      Params.assign(index()->getFunctionType()->param_begin(),
                    index()->getFunctionType()->param_end());
    F = Function::Create(FunctionType::get(RetTy, Params, false),
                         GlobalValue::InternalLinkage,
                         Info.Name + Suffix[int(O)], M);
    F->addFnAttr(Attribute::InlineHint);
    auto *Entry = BasicBlock::Create(C, "", F);
    auto *Miss = BasicBlock::Create(C, "miss", F);
    IRBuilder<> B(Entry);
    if (Empty) {
      B.CreateBr(Miss);
    } else {
      auto *Hit = BasicBlock::Create(C, "hit", F);
      SmallVector<Value *> Args;
      for (Argument &A : F->args())
        Args.push_back(&A);
      Value *Pos = B.CreateCall(index(), Args);
      B.CreateCondBr(B.CreateICmpSLT(Pos, ConstantInt::get(I64, 0)), Miss, Hit);
      B.SetInsertPoint(Hit);
      B.CreateRet(result(B, O, Pos, RetTy));
    }
    B.SetInsertPoint(Miss);
    if (O == Op::At) {
      FunctionCallee Throw = M.getOrInsertFunction(
          "_ZSt20__throw_out_of_rangePKc", Type::getVoidTy(C), Ptr);
      B.CreateCall(Throw, {bytes("map::at")})->setDoesNotReturn();
      B.CreateUnreachable();
    } else if (O == Op::Find) {
      B.CreateRet(header());
    } else {
      B.CreateRet(ConstantInt::get(RetTy, 0));
    }
    return F;
  }

  // If Key is a temporary std::string built from a literal and only used by
  // this lookup, return the literal.
  std::optional<StringRef> literalKey(Value *Key, CallBase *Lookup) {
    auto *A = dyn_cast<AllocaInst>(Key);
    if (!A)
      return std::nullopt;
    std::optional<StringRef> Lit;
    for (User *U : A->users()) {
      auto *CB = dyn_cast<CallBase>(U);
      if (!CB)
        return std::nullopt;
      if (CB == Lookup || CB->isLifetimeStartOrEnd())
        continue;
      Function *F = CB->getCalledFunction();
      if (!F || CB->getArgOperand(0) != A)
        return std::nullopt;
      StringRef N = F->getName();
      if (!N.consume_front("_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE"))
        return std::nullopt;
      if (N == "D2Ev" || N == "D1Ev")
        continue;
      if (Lit || !(N == "C2IS3_EEPKcRKS3_" || N == "C1IS3_EEPKcRKS3_" ||
                   N == "C2EPKcRKS3_" || N == "C1EPKcRKS3_"))
        return std::nullopt;
      auto *G = dyn_cast<GlobalVariable>(CB->getArgOperand(1));
      if (!G || !G->isConstant() || !G->hasDefinitiveInitializer())
        return std::nullopt;
      auto *D = dyn_cast<ConstantDataSequential>(G->getInitializer());
      if (!D || !D->isCString())
        return std::nullopt;
      Lit = D->getAsCString();
    }
    return Lit;
  }

  unsigned redirectCalls() {
    SmallVector<std::pair<CallBase *, Op>> Sites;
    for (User *U : Map->users())
      if (auto *CB = dyn_cast<CallBase>(U))
        if (Function *F = CB->getCalledFunction())
          if (auto It = Info.Methods.find(F->getName().str());
              It != Info.Methods.end() && CB->arg_size() == 2 &&
              CB->getArgOperand(0) == Map)
            Sites.push_back({CB, It->second});

    for (auto [CB, O] : Sites) {
      IRBuilder<> B(CB);
      Value *Key = CB->getArgOperand(1);
      Function *F = helper(O, CB->getType());
      SmallVector<Value *> Args;
      if (Info.Elems.empty()) {
      } else if (!stringKey()) {
        Args = {B.CreateLoad(F->getArg(0)->getType(), Key)};
      } else if (auto Lit = literalKey(Key, CB)) {
        Args = {bytes(*Lit), ConstantInt::get(I64, Lit->size())};
      } else {
        Args = {B.CreateLoad(Ptr, Key),
                B.CreateLoad(I64, B.CreateConstInBoundsGEP1_64(I8, Key, 8))};
      }
      CallBase *New;
      if (auto *II = dyn_cast<InvokeInst>(CB))
        New = B.CreateInvoke(F, II->getNormalDest(), II->getUnwindDest(), Args);
      else
        New = B.CreateCall(F, Args);
      New->setDebugLoc(CB->getDebugLoc());
      CB->replaceAllUsesWith(New);
      CB->eraseFromParent();
    }
    return Sites.size();
  }
};

struct ConstMapFoldPass : PassInfoMixin<ConstMapFoldPass> {
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &) {
    if (cmf::Folds.empty())
      return PreservedAnalyses::all();
    for (const MapInfo &Info : cmf::Folds)
      Rewriter(M, Info).run();
    cmf::Folds.clear();
    return PreservedAnalyses::none();
  }
  static bool isRequired() { return true; }
};

} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "ConstMapFold", "0.1", [](PassBuilder &PB) {
            PB.registerPipelineStartEPCallback(
                [](ModulePassManager &MPM, OptimizationLevel) {
                  MPM.addPass(ConstMapFoldPass());
                });
          }};
}
