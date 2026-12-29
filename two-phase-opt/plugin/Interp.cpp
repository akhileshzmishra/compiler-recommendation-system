#include "two-phase-opt/plugin/TwoPhase.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Operator.h"
#include <unordered_map> // for std::__detail::_Prime_rehash_policy
using namespace llvm;

Interp::Interp(Module &M, uint64_t Max) : M(M), DL(M.getDataLayout()), MaxSteps(Max) {
  Mem.emplace_back();
  Mem[0].Kind = Block::Null;
}
bool Interp::fail(const Twine &T) {
  if (Why.empty()) Why = T.str();
  return false;
}

int Interp::blockFor(GlobalValue *G) {
  auto It = GlobalBlock.find(G);
  if (It != GlobalBlock.end()) return It->second;
  int Id = Mem.size();
  GlobalBlock[G] = Id;
  Mem.emplace_back();
  Mem[Id].GV = G;
  auto *GV = dyn_cast<GlobalVariable>(G);
  Mem[Id].Kind = GV ? Block::Global : Block::Func;
  if (GV && GV->getValueType()->isSized()) {
    uint64_t N = DL.getTypeAllocSize(GV->getValueType());
    Mem[Id].Data.resize(N);
    // Only truly constant data may be read; other globals can change at run time.
    Mem[Id].Init.assign(N, 0);
    if (GV->isConstant() && GV->hasDefinitiveInitializer() && !writeConst(Id, 0, GV->getInitializer()))
      Mem[Id].Init.assign(N, 0);
  }
  return Id;
}
int Interp::allowWrites(GlobalVariable *GV) {
  int B = blockFor(GV);
  if (!GV->hasDefinitiveInitializer() || !writeConst(B, 0, GV->getInitializer())) fail("its starting value is unknown");
  Mem[B].Writable = true;
  return B;
}

bool Interp::writeConst(int B, int64_t Off, Constant *C) {
  Type *T = C->getType();
  uint64_t N = DL.getTypeStoreSize(T);
  if (isa<UndefValue>(C)) return true;
  if (C->isNullValue()) {
    std::fill_n(Mem[B].Init.begin() + Off, N, 1);
    return true;
  }
  if (auto *S = dyn_cast<StructType>(T)) {
    for (unsigned I = 0; I < S->getNumElements(); I++)
      if (!writeConst(B, Off + DL.getStructLayout(S)->getElementOffset(I), C->getAggregateElement(I))) return false;
    return true;
  }
  if (auto *A = dyn_cast<ArrayType>(T)) {
    uint64_t E = DL.getTypeAllocSize(A->getElementType());
    for (unsigned I = 0; I < A->getNumElements(); I++)
      if (!writeConst(B, Off + I * E, C->getAggregateElement(I))) return false;
    return true;
  }
  Val V;
  if (!constant(C, V)) return false;
  bool W = Mem[B].Writable;
  Mem[B].Writable = true;
  bool Ok = store({B, Off}, T, V);
  Mem[B].Writable = W;
  return Ok;
}

bool Interp::constant(Constant *C, Val &Out) {
  if (auto *CI = dyn_cast<ConstantInt>(C)) return Out = Val::bits(CI->getValue()), true;
  if (auto *CF = dyn_cast<ConstantFP>(C)) return Out = Val::bits(CF->getValueAPF().bitcastToAPInt()), true;
  if (isa<ConstantPointerNull>(C)) return Out = Val::ptr({}), true;
  if (isa<UndefValue>(C)) return Out = Val(), true;
  if (C->getType()->isPointerTy()) {
    APInt Off(64, 0);
    auto *Base = C->stripAndAccumulateConstantOffsets(DL, Off, true);
    if (auto *G = dyn_cast<GlobalValue>(Base)) return Out = Val::ptr({blockFor(G), Off.getSExtValue()}), true;
  }
  if (C->getType()->isAggregateType()) {
    Val V;
    V.Kind = Val::Agg;
    for (unsigned I = 0; Constant *E = C->getAggregateElement(I); I++) {
      V.Elts.emplace_back();
      if (!constant(E, V.Elts.back())) return false;
    }
    return Out = V, true;
  }
  return fail("a constant it cannot evaluate");
}

bool Interp::access(Ptr P, uint64_t N, bool Write) {
  Block &B = Mem[P.Block];
  if (B.Kind == Block::Null || B.Kind == Block::Func || B.Freed || P.Off < 0 || uint64_t(P.Off) + N > B.Data.size())
    return fail("an invalid memory access");
  if (Write && B.Kind == Block::Global && !B.Writable) return fail("it writes to another global variable");
  return true;
}
bool Interp::load(Ptr P, Type *T, Val &Out) {
  if (!T->isIntegerTy() && !T->isPointerTy() && !T->isFloatTy() && !T->isDoubleTy())
    return fail("a load of an unsupported type");
  uint64_t N = DL.getTypeStoreSize(T);
  if (!access(P, N, false)) return false;
  Block &B = Mem[P.Block];
  if (B.Kind == Block::Global && !B.Writable) {
    auto *GV = cast<GlobalVariable>(B.GV);
    if (!GV->isConstant() || !GV->hasDefinitiveInitializer()) return fail("it reads a global variable that may change");
  }
  auto It = B.Ptrs.lower_bound(P.Off - 7);
  if (It != B.Ptrs.end() && It->first < P.Off + int64_t(N)) {
    if (It->first != P.Off || N != 8) return fail("it reads part of a pointer");
    return Out = Val::ptr(It->second), true;
  }
  APInt A(N * 8, 0);
  for (uint64_t I = 0; I < N; I++) {
    if (!B.Init[P.Off + I]) return Out = Val(), true;
    A.insertBits(APInt(8, B.Data[P.Off + I]), I * 8);
  }
  if (T->isPointerTy()) return A.isZero() ? (Out = Val::ptr({}), true) : fail("an integer used as a pointer");
  Out = Val::bits(T->isIntegerTy() ? A.trunc(T->getIntegerBitWidth()) : A);
  return true;
}
bool Interp::store(Ptr P, Type *T, const Val &V) {
  if (!T->isIntegerTy() && !T->isPointerTy() && !T->isFloatTy() && !T->isDoubleTy())
    return fail("a store of an unsupported type");
  uint64_t N = DL.getTypeStoreSize(T);
  if (!access(P, N, true)) return false;
  Block &B = Mem[P.Block];
  auto It = B.Ptrs.lower_bound(P.Off - 7);
  while (It != B.Ptrs.end() && It->first < P.Off + int64_t(N)) {
    if (It->first < P.Off || It->first + 8 > P.Off + int64_t(N)) return fail("it overwrites part of a pointer");
    It = B.Ptrs.erase(It);
  }
  if (V.Kind == Val::Pointer && V.P.Block) {
    if (N != 8) return fail("it stores part of a pointer");
    B.Ptrs[P.Off] = V.P;
  }
  APInt A = V.Kind == Val::Bits ? V.I.zext(std::max<unsigned>(N * 8, V.I.getBitWidth())) : APInt(N * 8, 0);
  if (V.Kind == Val::Pointer && !V.P.Block && V.P.Off) return fail("an integer used as a pointer");
  for (uint64_t I = 0; I < N; I++) {
    B.Data[P.Off + I] = A.extractBitsAsZExtValue(8, I * 8);
    B.Init[P.Off + I] = V.Kind != Val::Poison;
  }
  return true;
}
bool Interp::copy(Ptr D, Ptr S, uint64_t N) {
  if (!N) return true;
  if (!access(S, N, false) || !access(D, N, true)) return false;
  if (Mem[S.Block].Kind == Block::Global && !Mem[S.Block].Writable &&
      !cast<GlobalVariable>(Mem[S.Block].GV)->isConstant())
    return fail("it reads a global variable that may change");
  auto cut = [&](Ptr P) {
    auto &Ps = Mem[P.Block].Ptrs;
    auto A = Ps.lower_bound(P.Off - 7);
    auto E = Ps.lower_bound(P.Off);
    auto L = Ps.lower_bound(P.Off + int64_t(N) - 7);
    return A != E || (L != Ps.end() && L->first < P.Off + int64_t(N));
  };
  if (cut(S) || cut(D)) return fail("it copies part of a pointer");
  std::vector<uint8_t> Dt(Mem[S.Block].Data.begin() + S.Off, Mem[S.Block].Data.begin() + S.Off + N);
  std::vector<char> In(Mem[S.Block].Init.begin() + S.Off, Mem[S.Block].Init.begin() + S.Off + N);
  std::vector<std::pair<int64_t, Ptr>> Ps;
  for (auto I = Mem[S.Block].Ptrs.lower_bound(S.Off); I != Mem[S.Block].Ptrs.end() && I->first < S.Off + int64_t(N);
       ++I)
    Ps.push_back({I->first - S.Off, I->second});
  Block &B = Mem[D.Block];
  B.Ptrs.erase(B.Ptrs.lower_bound(D.Off), B.Ptrs.lower_bound(D.Off + int64_t(N)));
  std::copy(Dt.begin(), Dt.end(), B.Data.begin() + D.Off);
  std::copy(In.begin(), In.end(), B.Init.begin() + D.Off);
  for (auto &[O, P] : Ps) B.Ptrs[D.Off + O] = P;
  return true;
}

// libstdc++'s tree insertion lives in its shared library, so it is modelled
// here. Node layout: colour (0 red, 1 black) at 0, parent 8, left 16, right 24.
bool Interp::rbInsert(bool Left, Ptr X, Ptr P, Ptr H) {
  Type *PT = PointerType::getUnqual(M.getContext()), *IT = Type::getInt32Ty(M.getContext());
  bool Ok = true;
  auto get = [&](Ptr N, int O) {
    Val V;
    Ok = Ok && load({N.Block, N.Off + O}, PT, V) && V.Kind == Val::Pointer;
    return V.P;
  };
  auto set = [&](Ptr N, int O, Ptr V) { Ok = Ok && store({N.Block, N.Off + O}, PT, Val::ptr(V)); };
  auto col = [&](Ptr N) {
    Val V;
    Ok = Ok && load(N, IT, V) && V.Kind == Val::Bits;
    return Ok ? V.I.getZExtValue() : 1;
  };
  auto paint = [&](Ptr N, int C) { Ok = Ok && store(N, IT, Val::bits(APInt(32, C))); };
  enum { Par = 8, L = 16, R = 24 };
  set(X, Par, P);
  set(X, L, {});
  set(X, R, {});
  paint(X, 0);
  if (Left) {
    set(P, L, X);
    if (P == H) {
      set(H, Par, X);
      set(H, R, X);
    } else if (P == get(H, L))
      set(H, L, X);
  } else {
    set(P, R, X);
    if (P == get(H, R)) set(H, R, X);
  }
  auto rotate = [&](Ptr N, int A, int B) { // A side child of N moves up
    Ptr Y = get(N, A), YB = get(Y, B);
    set(N, A, YB);
    if (YB.Block) set(YB, Par, N);
    Ptr Up = get(N, Par);
    set(Y, Par, Up);
    if (N == get(H, Par))
      set(H, Par, Y);
    else if (N == get(Up, L))
      set(Up, L, Y);
    else
      set(Up, R, Y);
    set(Y, B, N);
    set(N, Par, Y);
  };
  while (Ok && !(X == get(H, Par)) && col(get(X, Par)) == 0) {
    Ptr Pa = get(X, Par), G = get(Pa, Par);
    int A = Pa == get(G, L) ? L : R, B = A == L ? R : L;
    Ptr U = get(G, B);
    if (U.Block && col(U) == 0) {
      paint(Pa, 1);
      paint(U, 1);
      paint(G, 0);
      X = G;
    } else {
      if (X == get(Pa, B)) {
        X = Pa;
        rotate(X, B, A);
      }
      paint(get(X, Par), 1);
      Ptr G2 = get(get(X, Par), Par);
      paint(G2, 0);
      rotate(G2, A, B);
    }
  }
  if (Ok) paint(get(H, Par), 1);
  return Ok || fail("a malformed tree");
}
bool Interp::rbStep(Ptr X, bool Fwd, Val &Out) {
  Type *PT = PointerType::getUnqual(M.getContext());
  bool Ok = true;
  auto get = [&](Ptr N, int O) {
    Val V;
    Ok = Ok && load({N.Block, N.Off + O}, PT, V) && V.Kind == Val::Pointer;
    return V.P;
  };
  int A = Fwd ? 24 : 16, B = Fwd ? 16 : 24;
  if (!Fwd) { // stepping back from the header gives the rightmost node
    Val C;
    if (!load(X, Type::getInt32Ty(M.getContext()), C) || C.Kind != Val::Bits) return fail("a malformed tree");
    if (C.I == 0 && get(get(X, 8), 8) == X) return Out = Val::ptr(get(X, 24)), Ok;
  }
  Ptr C = get(X, A);
  if (C.Block) {
    while (Ok && get(C, B).Block) C = get(C, B);
    X = C;
  } else {
    Ptr Y = get(X, 8);
    while (Ok && X == get(Y, A)) {
      X = Y;
      Y = get(Y, 8);
    }
    if (!Fwd || !(get(X, 24) == Y)) X = Y;
  }
  Out = Val::ptr(X);
  return Ok || fail("a malformed tree");
}

bool Interp::call(CallBase &CB, std::vector<Val> &A, Val &Out) {
  Function *F = CB.getCalledFunction();
  if (!F) return fail("an indirect call");
  auto num = [&](unsigned I) { return A[I].I.getZExtValue(); };
  for (unsigned I = 0; I < A.size(); I++)
    if (A[I].Kind == Val::Poison && CB.isPassingUndefUB(I)) return fail("an uninitialised argument");
  auto allBits = [&](unsigned N) {
    for (unsigned I = 0; I < N; I++)
      if (A[I].Kind != Val::Bits) return false;
    return true;
  };
  if (auto *MI = dyn_cast<MemIntrinsic>(&CB)) {
    if (MI->isVolatile() || A[0].Kind != Val::Pointer || A[2].Kind != Val::Bits)
      return fail("an unsupported memory operation");
    if (isa<MemTransferInst>(MI)) return A[1].Kind == Val::Pointer ? copy(A[0].P, A[1].P, num(2)) : fail("a bad copy");
    uint64_t Len = num(2);
    if (!Len) return true;
    if (!access(A[0].P, Len, true)) return false;
    auto &Ps = Mem[A[0].P.Block].Ptrs; // whole pointers inside the range go first
    for (auto It = Ps.lower_bound(A[0].P.Off); It != Ps.end() && It->first + 8 <= A[0].P.Off + int64_t(Len);)
      It = Ps.erase(It);
    for (uint64_t I = 0; I < Len; I++)
      if (!store({A[0].P.Block, A[0].P.Off + int64_t(I)}, Type::getInt8Ty(M.getContext()), A[1])) return false;
    return true;
  }
  switch (F->getIntrinsicID()) {
  case Intrinsic::not_intrinsic: break;
  case Intrinsic::lifetime_start:
  case Intrinsic::lifetime_end:
  case Intrinsic::assume:
  case Intrinsic::dbg_value:
  case Intrinsic::dbg_declare:
  case Intrinsic::experimental_noalias_scope_decl: return true;
  case Intrinsic::invariant_start:
  case Intrinsic::invariant_end: return true;
  case Intrinsic::expect: return Out = A[0], true;
  case Intrinsic::umax:
  case Intrinsic::umin:
  case Intrinsic::smax:
  case Intrinsic::smin: {
    if (!allBits(2))
      return A[0].Kind == Val::Pointer || A[1].Kind == Val::Pointer ? fail("min or max of a pointer") : true;
    const APInt &X = A[0].I, &Y = A[1].I;
    auto ID = F->getIntrinsicID();
    bool First = ID == Intrinsic::umax   ? X.uge(Y)
                 : ID == Intrinsic::umin ? X.ule(Y)
                 : ID == Intrinsic::smax ? X.sge(Y)
                                         : X.sle(Y);
    return Out = First ? A[0] : A[1], true;
  }
  case Intrinsic::ctpop:
    if (allBits(1)) return Out = Val::bits(APInt(A[0].I.getBitWidth(), A[0].I.popcount())), true;
    return fail("an unsupported intrinsic");
  case Intrinsic::ctlz:
  case Intrinsic::cttz: {
    if (!allBits(1) || A[0].I.isZero()) return fail("an unsupported intrinsic");
    unsigned N = F->getIntrinsicID() == Intrinsic::ctlz ? A[0].I.countl_zero() : A[0].I.countr_zero();
    return Out = Val::bits(APInt(A[0].I.getBitWidth(), N)), true;
  }
  case Intrinsic::abs:
    if (allBits(1) && !A[0].I.isMinSignedValue()) return Out = Val::bits(A[0].I.abs()), true;
    return fail("an unsupported intrinsic");
  case Intrinsic::fshl:
  case Intrinsic::fshr: {
    if (!allBits(3)) return fail("an unsupported intrinsic");
    unsigned W = A[0].I.getBitWidth(), S = A[2].I.urem(W);
    if (F->getIntrinsicID() == Intrinsic::fshr)
      S = (W - S) % W,
      Out = S || A[2].I.urem(W) ? Val::bits(A[0].I.shl(S) | (S ? A[1].I.lshr(W - S) : APInt(W, 0))) : A[1];
    else
      Out = Val::bits(A[0].I.shl(S) | (S ? A[1].I.lshr(W - S) : APInt(W, 0)));
    return true;
  }
  default: return fail("the intrinsic " + F->getName());
  }
  StringRef N = F->getName();
  if (N == "_Znwm" || N == "_Znam") {
    if (!allBits(1) || num(0) > (1u << 24)) return fail("a very large allocation");
    Mem.emplace_back();
    Mem.back().Data.resize(num(0));
    Mem.back().Init.assign(num(0), 0);
    return Out = Val::ptr({int(Mem.size()) - 1, 0}), true;
  }
  if (N == "_ZdlPv" || N == "_ZdlPvm" || N == "_ZdaPv" || N == "_ZdaPvm") {
    if (A[0].Kind != Val::Pointer) return fail("a bad delete");
    if (!A[0].P.Block) return true;
    Block &B = Mem[A[0].P.Block];
    if (B.Kind != Block::Heap || B.Freed || A[0].P.Off) return fail("a bad delete");
    return B.Freed = true;
  }
  if (N == "__cxa_atexit") {
    if (A[0].Kind != Val::Pointer || A[1].Kind != Val::Pointer || Mem[A[0].P.Block].Kind != Block::Func)
      return fail("an unusual exit handler");
    AtExit.push_back({cast<Function>(Mem[A[0].P.Block].GV), A[1].P});
    return Out = Val::bits(APInt(32, 0)), true;
  }
  if (N == "_ZSt29_Rb_tree_insert_and_rebalancebPSt18_Rb_tree_node_baseS0_RS_")
    return allBits(1) && A[1].Kind == Val::Pointer && A[2].Kind == Val::Pointer && A[3].Kind == Val::Pointer
               ? rbInsert(!A[0].I.isZero(), A[1].P, A[2].P, A[3].P)
               : fail("a malformed tree");
  if (N.starts_with("_ZSt18_Rb_tree_decrement") || N.starts_with("_ZSt18_Rb_tree_increment"))
    return A[0].Kind == Val::Pointer ? rbStep(A[0].P, N.contains("increment"), Out) : fail("a malformed tree");
#ifdef __GLIBCXX__
  // The table sizes come from the same library the program will link against.
  if (N == "_ZNKSt8__detail20_Prime_rehash_policy11_M_next_bktEm" ||
      N == "_ZNKSt8__detail20_Prime_rehash_policy14_M_need_rehashEmmm") {
    Type *I64 = Type::getInt64Ty(M.getContext());
    Val Load, Next;
    if (A[0].Kind != Val::Pointer || !load(A[0].P, Type::getFloatTy(M.getContext()), Load) || Load.Kind != Val::Bits ||
        !load({A[0].P.Block, A[0].P.Off + 8}, I64, Next) || Next.Kind != Val::Bits)
      return fail("a malformed hash table");
    std::__detail::_Prime_rehash_policy RP(Load.I.bitsToFloat());
    RP._M_next_resize = Next.I.getZExtValue();
    for (unsigned I = 1; I < A.size(); I++)
      if (A[I].Kind != Val::Bits) return fail("a malformed hash table");
    if (A.size() == 2) {
      Out = Val::bits(APInt(64, RP._M_next_bkt(num(1))));
    } else {
      auto R = RP._M_need_rehash(num(1), num(2), num(3));
      Out.Kind = Val::Agg;
      Out.Elts = {Val::bits(APInt(8, R.first)), Val::bits(APInt(64, R.first ? R.second : 0))};
    }
    return store({A[0].P.Block, A[0].P.Off + 8}, I64, Val::bits(APInt(64, RP._M_next_resize)));
  }
#endif
  if (N == "_ZSt11_Hash_bytesPKvmm" || N == "memcmp" || N == "bcmp" || N == "strlen" || N == "memchr") {
    auto bytes = [&](Ptr P, uint64_t Len, std::string &S) {
      for (uint64_t I = 0; I < Len; I++) {
        Val V;
        if (!load({P.Block, P.Off + int64_t(I)}, Type::getInt8Ty(M.getContext()), V)) return false;
        if (V.Kind != Val::Bits) return fail("uninitialised data");
        S.push_back(V.I.getZExtValue());
      }
      return true;
    };
    std::string S, T;
    if (A[0].Kind != Val::Pointer) return fail("a bad library call");
    if (N == "strlen") {
      do {
        if (!bytes({A[0].P.Block, A[0].P.Off + int64_t(S.size())}, 1, S)) return false;
      } while (S.back());
      return Out = Val::bits(APInt(64, S.size() - 1)), true;
    }
    if (N == "memchr") return fail("a call to memchr");
    if (N.starts_with("_ZSt11")) {
      if (A[1].Kind != Val::Bits || A[2].Kind != Val::Bits || !bytes(A[0].P, num(1), S)) return fail("a bad hash call");
      return Out = Val::bits(APInt(64, std::_Hash_bytes(S.data(), S.size(), num(2)))), true;
    }
    if (A[1].Kind != Val::Pointer || A[2].Kind != Val::Bits || !bytes(A[0].P, num(2), S) || !bytes(A[1].P, num(2), T))
      return fail("a bad library call");
    int C = S.compare(T);
    return Out = Val::bits(APInt(32, C < 0 ? -1 : C > 0, true)), true;
  }
  if (F->isDeclaration()) return fail("a call to " + N + ", whose code is not visible");
  return exec(F, A, Out);
}

std::optional<Val> Interp::run(Function *F, std::vector<Val> Args) {
  Val Out;
  if (!Why.empty() || !exec(F, Args, Out)) return std::nullopt;
  return Out;
}

bool Interp::exec(Function *F, std::vector<Val> &Args, Val &Out) {
  if (++Depth > 200) return fail("very deep recursion");
  if (Args.size() != F->arg_size()) return fail("a call with a mismatched signature");
  DenseMap<Value *, Val> Env;
  for (unsigned I = 0; I < Args.size(); I++) Env[F->getArg(I)] = Args[I];
  std::vector<int> Allocas;
  BasicBlock *BB = &F->getEntryBlock(), *Prev = nullptr;
  auto get = [&](Value *V, Val &O) {
    if (auto *C = dyn_cast<Constant>(V)) return constant(C, O);
    auto It = Env.find(V);
    if (It == Env.end()) return fail("an unsupported value");
    O = It->second;
    return true;
  };
  while (true) {
    BasicBlock *Next = nullptr;
    std::vector<std::pair<Value *, Val>> Phis;
    for (PHINode &P : BB->phis()) {
      Val V;
      if (!get(P.getIncomingValueForBlock(Prev), V)) return false;
      Phis.push_back({&P, V});
    }
    for (auto &[P, V] : Phis) Env[P] = V;
    for (Instruction &I : *BB) {
      if (isa<PHINode>(I)) continue;
      if (++Steps > MaxSteps) return fail("it takes too long to evaluate");
      Type *T = I.getType();
      Val R;
      if (auto *AI = dyn_cast<AllocaInst>(&I)) {
        auto Sz = AI->getAllocationSize(DL);
        if (!Sz || Sz->isScalable()) return fail("a variable-size local array");
        Mem.emplace_back();
        Mem.back().Kind = Block::Stack;
        Mem.back().Data.resize(*Sz);
        Mem.back().Init.assign(*Sz, 0);
        Allocas.push_back(Mem.size() - 1);
        R = Val::ptr({int(Mem.size()) - 1, 0});
      } else if (auto *L = dyn_cast<LoadInst>(&I)) {
        Val P;
        if (!L->isSimple()) return fail("a volatile or atomic access");
        if (!get(L->getPointerOperand(), P)) return false;
        if (P.Kind != Val::Pointer || !load(P.P, T, R)) return fail("a bad load");
      } else if (auto *S = dyn_cast<StoreInst>(&I)) {
        Val P, V;
        if (!S->isSimple()) return fail("a volatile or atomic access");
        if (!get(S->getPointerOperand(), P) || !get(S->getValueOperand(), V)) return false;
        if (P.Kind != Val::Pointer || !store(P.P, S->getValueOperand()->getType(), V)) return fail("a bad store");
        continue;
      } else if (auto *G = dyn_cast<GEPOperator>(&I)) {
        SmallMapVector<Value *, APInt, 4> Vars;
        APInt C(64, 0);
        Val P;
        if (!T->isPointerTy() || !G->collectOffset(DL, 64, Vars, C) || !get(G->getPointerOperand(), P))
          return fail("unsupported address arithmetic");
        for (auto &[V, Scale] : Vars) {
          Val X;
          if (!get(V, X)) return false;
          if (X.Kind != Val::Bits) return fail("unsupported address arithmetic");
          C += X.I.sextOrTrunc(64) * Scale;
        }
        if (G->hasNoUnsignedWrap() && C.isNegative()) return fail("unsupported address arithmetic");
        if (P.Kind == Val::Pointer) {
          P.P.Off += C.getSExtValue();
          // An out-of-range address may be undefined behaviour; do not guess.
          if (P.P.Block ? P.P.Off < 0 || uint64_t(P.P.Off) > Mem[P.P.Block].Data.size() : P.P.Off != 0)
            return fail("an out-of-range address");
          R = P;
        }
      } else if (auto *CB = dyn_cast<CallBase>(&I)) {
        std::vector<Val> A;
        if (isa<DbgInfoIntrinsic>(CB)) continue;
        for (Value *V : CB->args()) {
          A.emplace_back();
          if (V->getType()->isMetadataTy()) continue;
          if (!get(V, A.back())) return false;
        }
        if (CB->isInlineAsm() || !call(*CB, A, R)) return fail("inline assembly");
        if (auto *Inv = dyn_cast<InvokeInst>(CB)) Next = Inv->getNormalDest();
      } else if (auto *B = dyn_cast<BranchInst>(&I)) {
        Val C;
        if (B->isConditional()) {
          if (!get(B->getCondition(), C)) return false;
          if (C.Kind != Val::Bits) return fail("a decision on uninitialised data");
        }
        Next = B->getSuccessor(B->isConditional() && C.I.isZero());
      } else if (auto *SW = dyn_cast<SwitchInst>(&I)) {
        Val C;
        if (!get(SW->getCondition(), C)) return false;
        if (C.Kind != Val::Bits) return fail("a decision on uninitialised data");
        Next = SW->findCaseValue(ConstantInt::get(M.getContext(), C.I))->getCaseSuccessor();
      } else if (auto *RI = dyn_cast<ReturnInst>(&I)) {
        if (RI->getReturnValue() && !get(RI->getReturnValue(), Out)) return false;
        for (int A : Allocas) Mem[A].Freed = true;
        Depth--;
        return true;
      } else if (auto *Sel = dyn_cast<SelectInst>(&I)) {
        Val C;
        if (!get(Sel->getCondition(), C)) return false;
        if (C.Kind != Val::Bits || C.I.getBitWidth() != 1) return fail("a decision on uninitialised data");
        if (!get(C.I.isZero() ? Sel->getFalseValue() : Sel->getTrueValue(), R)) return false;
      } else if (isa<ExtractValueInst>(I) || isa<InsertValueInst>(I)) {
        auto Idx =
            isa<ExtractValueInst>(I) ? cast<ExtractValueInst>(I).getIndices() : cast<InsertValueInst>(I).getIndices();
        Val A;
        if (Idx.size() != 1 || !get(I.getOperand(0), A)) return fail("a nested aggregate");
        if (A.Kind == Val::Poison) {
          auto *ST = dyn_cast<StructType>(I.getOperand(0)->getType());
          if (!ST) return fail("a nested aggregate");
          A.Kind = Val::Agg;
          A.Elts.resize(ST->getNumElements());
        }
        if (isa<ExtractValueInst>(I))
          R = A.Elts[Idx[0]];
        else {
          if (!get(I.getOperand(1), A.Elts[Idx[0]])) return false;
          R = A;
        }
      } else if (auto *Cmp = dyn_cast<ICmpInst>(&I)) {
        Val A, B;
        if (!get(I.getOperand(0), A) || !get(I.getOperand(1), B)) return false;
        if (A.Kind == Val::Bits && B.Kind == Val::Bits && Cmp->hasSameSign() && A.I.isNegative() != B.I.isNegative())
          R = Val();
        else if (A.Kind == Val::Bits && B.Kind == Val::Bits)
          R = Val::bits(APInt(1, ICmpInst::compare(A.I, B.I, Cmp->getPredicate())));
        else if (A.Kind == Val::Pointer && B.Kind == Val::Pointer) {
          if (A.P.Block == B.P.Block)
            R = Val::bits(APInt(
                1, ICmpInst::compare(APInt(64, A.P.Off, true), APInt(64, B.P.Off, true), Cmp->getUnsignedPredicate())));
          else {
            // Different objects differ, except that one-past-the-end is unknown.
            auto inside = [&](Ptr P) {
              return !P.Block || (P.Off >= 0 && uint64_t(P.Off) < Mem[P.Block].Data.size()) ||
                     Mem[P.Block].Kind == Block::Func;
            };
            bool Null = !A.P.Block || !B.P.Block;
            if (!Cmp->isEquality() || !(Null || (inside(A.P) && inside(B.P))))
              return fail("a comparison of unrelated addresses");
            R = Val::bits(APInt(1, Cmp->getPredicate() == ICmpInst::ICMP_NE));
          }
        } else if (A.Kind != Val::Poison && B.Kind != Val::Poison)
          return fail("a comparison of an address and a number");
      } else if (auto *FC = dyn_cast<FCmpInst>(&I)) {
        Val A, B;
        if (!get(I.getOperand(0), A) || !get(I.getOperand(1), B)) return false;
        Type *OT = I.getOperand(0)->getType();
        if (A.Kind != Val::Bits || B.Kind != Val::Bits || FC->getFastMathFlags().any() || OT->isVectorTy())
          return fail("unsupported floating point");
        R = Val::bits(APInt(1, FCmpInst::compare(APFloat(OT->getFltSemantics(), A.I),
                                                 APFloat(OT->getFltSemantics(), B.I), FC->getPredicate())));
      } else if (auto *BO = dyn_cast<BinaryOperator>(&I)) {
        Val A, B;
        if (!get(I.getOperand(0), A) || !get(I.getOperand(1), B)) return false;
        auto Op = BO->getOpcode();
        if (A.Kind == Val::Pointer || B.Kind == Val::Pointer) {
          if (Op == Instruction::Sub && A.Kind == Val::Pointer && B.Kind == Val::Pointer && A.P.Block == B.P.Block)
            R = Val::bits(APInt(64, A.P.Off - B.P.Off, true));
          else
            return fail("arithmetic on an address");
        } else if (A.Kind == Val::Bits && B.Kind == Val::Bits) {
          Type *BT = T;
          if (BT->isFloatTy() || BT->isDoubleTy()) {
            if (I.getFastMathFlags().any()) return fail("fast-math floating point");
            APFloat X(BT->getFltSemantics(), A.I), Y(BT->getFltSemantics(), B.I);
            auto RM = APFloat::rmNearestTiesToEven;
            if (Op == Instruction::FAdd)
              X.add(Y, RM);
            else if (Op == Instruction::FSub)
              X.subtract(Y, RM);
            else if (Op == Instruction::FMul)
              X.multiply(Y, RM);
            else if (Op == Instruction::FDiv)
              X.divide(Y, RM);
            else
              return fail("unsupported floating point");
            if (X.isNaN()) return fail("a NaN result");
            R = Val::bits(X.bitcastToAPInt());
          } else if (BT->isIntegerTy()) {
            // ConstantFolding applies nsw, nuw and exact and reports undefined behaviour.
            const APInt &X = A.I, &Y = B.I;
            unsigned W = X.getBitWidth();
            bool S = false, U = false, NSW = false, NUW = false, Ex = false;
            if (auto *O = dyn_cast<OverflowingBinaryOperator>(&I))
              NSW = O->hasNoSignedWrap(), NUW = O->hasNoUnsignedWrap();
            if (auto *E = dyn_cast<PossiblyExactOperator>(&I)) Ex = E->isExact();
            bool Bad = false;
            APInt Z(W, 0);
            switch (Op) {
            case Instruction::Add:
              Z = X.sadd_ov(Y, S);
              (void)X.uadd_ov(Y, U);
              break;
            case Instruction::Sub:
              Z = X.ssub_ov(Y, S);
              (void)X.usub_ov(Y, U);
              break;
            case Instruction::Mul:
              Z = X.smul_ov(Y, S);
              (void)X.umul_ov(Y, U);
              break;
            case Instruction::And: Z = X & Y; break;
            case Instruction::Or:
              Z = X | Y;
              Bad = cast<PossiblyDisjointInst>(I).isDisjoint() && X.intersects(Y);
              break;
            case Instruction::Xor: Z = X ^ Y; break;
            case Instruction::Shl:
            case Instruction::LShr:
            case Instruction::AShr:
              if (Y.uge(W)) {
                Bad = true;
                break;
              }
              if (Op == Instruction::Shl) {
                Z = X.sshl_ov(Y, S);
                (void)X.ushl_ov(Y, U);
              } else {
                Z = Op == Instruction::LShr ? X.lshr(Y) : X.ashr(Y);
                Bad = Ex && Z.shl(Y) != X;
              }
              break;
            case Instruction::UDiv:
            case Instruction::URem:
            case Instruction::SDiv:
            case Instruction::SRem:
              if (Y.isZero() ||
                  ((Op == Instruction::SDiv || Op == Instruction::SRem) && X.isMinSignedValue() && Y.isAllOnes()))
                return fail("an undefined division");
              Z = Op == Instruction::UDiv   ? X.udiv(Y)
                  : Op == Instruction::URem ? X.urem(Y)
                  : Op == Instruction::SDiv ? X.sdiv(Y)
                                            : X.srem(Y);
              Bad = Ex && Z * Y != X;
              break;
            default: return fail("an unsupported operation");
            }
            if (!Bad && !(NSW && S) && !(NUW && U)) R = Val::bits(Z);
          } else
            return fail("a vector operation");
        } else if (I.isIntDivRem())
          return fail("an undefined division");
      } else if (auto *CI = dyn_cast<CastInst>(&I)) {
        Val A;
        if (!get(I.getOperand(0), A)) return false;
        Type *From = CI->getSrcTy();
        if (T->isVectorTy() || From->isVectorTy()) return fail("a vector operation");
        if (A.Kind == Val::Pointer) {
          if (!isa<PtrToIntInst>(I) && !isa<IntToPtrInst>(I)) return fail("arithmetic on an address");
          if (DL.getTypeSizeInBits(T) != 64) return fail("arithmetic on an address");
          R = A;
        } else if (A.Kind == Val::Bits) {
          unsigned W = T->getPrimitiveSizeInBits();
          switch (CI->getOpcode()) {
          case Instruction::Trunc: {
            APInt Z = A.I.trunc(W);
            auto *TI = cast<TruncInst>(CI);
            if (!(TI->hasNoUnsignedWrap() && Z.zext(A.I.getBitWidth()) != A.I) &&
                !(TI->hasNoSignedWrap() && Z.sext(A.I.getBitWidth()) != A.I))
              R = Val::bits(Z);
            break;
          }
          case Instruction::ZExt:
            if (!(I.hasNonNeg() && A.I.isNegative())) R = Val::bits(A.I.zext(W));
            break;
          case Instruction::SExt: R = Val::bits(A.I.sext(W)); break;
          case Instruction::BitCast: R = A; break;
          case Instruction::SIToFP:
          case Instruction::UIToFP: {
            if (!T->isFloatTy() && !T->isDoubleTy()) return fail("unsupported floating point");
            if (I.getOpcode() == Instruction::UIToFP && I.hasNonNeg() && A.I.isNegative())
              return fail("unsupported floating point");
            APFloat X(T->getFltSemantics());
            X.convertFromAPInt(A.I, isa<SIToFPInst>(I), APFloat::rmNearestTiesToEven);
            R = Val::bits(X.bitcastToAPInt());
            break;
          }
          case Instruction::FPToSI:
          case Instruction::FPToUI: {
            APSInt Z(W, isa<FPToUIInst>(I));
            bool Exact;
            if (APFloat(From->getFltSemantics(), A.I).convertToInteger(Z, APFloat::rmTowardZero, &Exact) &
                APFloat::opInvalidOp)
              return fail("an out-of-range conversion");
            R = Val::bits(Z);
            break;
          }
          case Instruction::FPExt:
          case Instruction::FPTrunc: {
            APFloat X(From->getFltSemantics(), A.I);
            bool Loses;
            if (I.getFastMathFlags().any() || X.isNaN()) return fail("unsupported floating point");
            X.convert(T->getFltSemantics(), APFloat::rmNearestTiesToEven, &Loses);
            R = Val::bits(X.bitcastToAPInt());
            break;
          }
          case Instruction::IntToPtr:
            if (!A.I.isZero()) return fail("an integer used as a pointer");
            R = Val::ptr({});
            break;
          default: return fail("an unsupported conversion");
          }
        }
      } else if (isa<FreezeInst>(I)) {
        if (!get(I.getOperand(0), R)) return false;
        if (R.Kind == Val::Poison) return fail("uninitialised data");
      } else
        return fail(Twine("an unsupported operation (") + I.getOpcodeName() + ")");
      if (!T->isVoidTy()) Env[&I] = R;
    }
    if (!Next) return fail("an exception or unreachable code");
    Prev = BB;
    BB = Next;
  }
}
