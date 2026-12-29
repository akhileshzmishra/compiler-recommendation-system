// Points-to proof that a start-up-initialised object never changes again.
//
// The starting point is the exact memory the initialiser produced (from
// Interp). Every pointer the program can obtain from the object is followed,
// with the exact set of places it can point to. Reads are fine. Anything that
// could write, free, or hide the pointer from this analysis is a rejection.
// It knows nothing about containers; only a few library functions by name.
#include "TwoPhase.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Operator.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include <numeric>
using namespace llvm;

namespace {
struct Place { // Base, Base +- Stride, Base +- 2*Stride, ...
  int Block;
  int64_t Base;
  int64_t Stride;
  bool operator==(const Place &O) const { return Block == O.Block && Base == O.Base && Stride == O.Stride; }
  bool operator<(const Place &O) const { return std::tie(Block, Base, Stride) < std::tie(O.Block, O.Base, O.Stride); }
};
struct Info {
  std::set<Place> Places;
  bool Own = false; // obtained from the object itself, not from a caller
};

// Library functions that only read through the listed arguments.
const std::map<std::string, std::vector<unsigned>> ReadOnly = {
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

class Follow {
  GlobalVariable *GV;
  Function *Init;
  const std::vector<Block> &Mem;
  const DataLayout &DL;
  std::map<Value *, Info> Known;
  std::vector<Value *> Work;
  size_t Total = 0;

public:
  std::string Why;
  Follow(GlobalVariable *GV, Function *Init, const std::vector<Block> &Mem)
      : GV(GV), Init(Init), Mem(Mem), DL(GV->getParent()->getDataLayout()) {}

  bool fail(const Twine &T, Value *V = nullptr) {
    if (Why.empty()) {
      Why = T.str();
      if (auto *I = dyn_cast_or_null<Instruction>(V)) Why += " in " + I->getFunction()->getName().str();
    }
    return false;
  }
  void add(Value *V, const std::set<Place> &S, bool Own) {
    Info &I = Known[V];
    auto Before = I.Places;
    for (const Place &P : S) {
      // Addresses outside the block cannot be used for an access.
      if (!P.Stride && (P.Base < 0 || uint64_t(P.Base) > Mem[P.Block].Data.size())) continue;
      auto Lo = I.Places.lower_bound({P.Block, INT64_MIN, INT64_MIN}),
           Hi = I.Places.lower_bound({P.Block + 1, INT64_MIN, INT64_MIN});
      if (I.Places.count(P) || std::any_of(Lo, Hi, [&](const Place &Q) {
            return Q.Stride && P.Stride % Q.Stride == 0 && (P.Base - Q.Base) % Q.Stride == 0;
          }))
        continue;
      if (std::distance(Lo, Hi) < 16) {
        I.Places.insert(P);
        continue;
      }
      // A pointer that steps through the block: keep the step, not each place.
      Place W = P;
      for (auto Q = Lo; Q != Hi; ++Q) W.Stride = std::gcd(std::gcd(W.Stride, Q->Stride), std::abs(Q->Base - W.Base));
      if (W.Stride) W.Base = ((W.Base % W.Stride) + W.Stride) % W.Stride;
      I.Places.erase(Lo, Hi);
      I.Places.insert(W);
    }
    bool Changed = I.Places != Before || (Own && !I.Own);
    I.Own |= Own;
    Total += Changed ? I.Places.size() : 0;
    if (Changed) Work.push_back(V);
  }
  bool ours(int B) const { return Mem[B].Kind == Block::Heap || Mem[B].GV == GV; }

  // Calls Fn(slot, pointer) for pointers overlapping a read of N bytes at P.
  template <class T> void slots(const Place &P, uint64_t N, T Fn) {
    for (auto &[Off, Tgt] : Mem[P.Block].Ptrs) {
      int64_t D = Off - P.Base; // a read at P.Base + k*Stride overlaps [Off, Off+8)
      bool Hit = P.Stride == 0 ? D > -8 && D < int64_t(N) : [&] {
        int64_t R = ((D % P.Stride) + P.Stride) % P.Stride;
        return R < int64_t(N) || R > P.Stride - 8;
      }();
      if (Hit) Fn(Off, Tgt);
    }
  }
  std::set<Place> allPointers() {
    std::set<Place> S;
    for (auto &B : Mem)
      if (B.Kind == Block::Heap || B.GV == GV)
        for (auto &[O, P] : B.Ptrs)
          if (ours(P.Block)) S.insert({P.Block, P.Off, 0});
    return S;
  }

  bool call(CallBase &CB, Use &U, const Info &In) {
    if (!CB.isArgOperand(&U))
      return CB.isBundleOperand(&U) ? isa<AssumeInst>(CB) || fail("passed in an operand bundle", &CB)
                                    : fail("called as a function", &CB);
    unsigned N = CB.getArgOperandNo(&U);
    Function *F = CB.getCalledFunction();
    if (!F) return fail("passed to a function called through a pointer", &CB);
    if (auto *MT = dyn_cast<MemTransferInst>(&CB)) {
      if (N != 1 || MT->isVolatile()) return fail("written to", &CB);
      auto *Len = dyn_cast<ConstantInt>(MT->getLength());
      bool Leak = false;
      for (const Place &P : In.Places) {
        uint64_t L = Len ? Len->getZExtValue() : Mem[P.Block].Data.size();
        slots(P, L, [&](int64_t, Ptr) { Leak = true; });
      }
      return !Leak || fail("copied together with the pointers inside it", &CB);
    }
    switch (F->getIntrinsicID()) {
    case Intrinsic::lifetime_start:
    case Intrinsic::lifetime_end:
    case Intrinsic::assume:
    case Intrinsic::dbg_value:
    case Intrinsic::prefetch: return true;
    case Intrinsic::not_intrinsic: break;
    default: return fail("used by " + F->getName(), &CB);
    }
    std::string Name = F->getName().str();
    if (Name == "memchr" && N == 0) {
      std::set<Place> S;
      for (Place P : In.Places) S.insert({P.Block, P.Base, 1});
      return add(&CB, S, In.Own), true;
    }
    if (Name.rfind("_ZSt18_Rb_tree_increment", 0) == 0 || Name.rfind("_ZSt18_Rb_tree_decrement", 0) == 0)
      return add(&CB, allPointers(), In.Own), true;
    if (auto It = ReadOnly.find(Name); It != ReadOnly.end())
      return is_contained(It->second, N) || fail("changed by " + Name, &CB);
    if (F->isDeclaration() || F->isVarArg() || N >= F->arg_size())
      return fail("passed to " + Name + ", whose code is not visible,", &CB);
    if (!F->isDefinitionExact() && !F->hasLinkOnceODRLinkage() && !F->hasWeakODRLinkage())
      return fail("passed to " + Name + ", which may be replaced,", &CB);
    if (!F->isDefinitionExact()) Odr.insert(F);
    add(F->getArg(N), In.Places, false);
    Own.insert({&CB, In.Own});
    if (auto It = Returns.find(F); It != Returns.end()) add(&CB, It->second.Places, It->second.Own || In.Own);
    return true;
  }
  std::map<Function *, Info> Returns;
  std::set<std::pair<CallBase *, bool>> Own;

  bool uses(Value *V, Info In) {
    for (Use &U : V->uses()) {
      User *W = U.getUser();
      if (auto *I = dyn_cast<Instruction>(W); I && I->getFunction() == Init) continue;
      if (auto *G = dyn_cast<GEPOperator>(W)) {
        SmallMapVector<Value *, APInt, 4> Vars;
        APInt C(64, 0);
        if (G->getType()->isVectorTy() || !G->collectOffset(DL, 64, Vars, C))
          return fail("unsupported address arithmetic", W);
        int64_t Stride = 0;
        for (auto &KV : Vars) Stride = std::gcd(Stride, std::abs(KV.second.getSExtValue()));
        std::set<Place> S;
        for (Place P : In.Places) {
          int64_t St = std::gcd(P.Stride, Stride), B = P.Base + C.getSExtValue();
          S.insert({P.Block, St ? ((B % St) + St) % St : B, St});
        }
        add(W, S, In.Own);
      } else if (isa<PHINode>(W) || isa<SelectInst>(W) || isa<FreezeInst>(W)) {
        add(W, In.Places, In.Own);
      } else if (isa<ICmpInst>(W)) {
      } else if (auto *P = dyn_cast<PtrToIntOperator>(W)) {
        for (User *X : P->users()) {
          auto *B = dyn_cast<BinaryOperator>(X);
          bool Diff = B && B->getOpcode() == Instruction::Sub && isa<PtrToIntOperator>(B->getOperand(0)) &&
                      isa<PtrToIntOperator>(B->getOperand(1));
          if (!Diff && !isa<ICmpInst>(X)) return fail("its address is used as a number", X);
        }
      } else if (auto *L = dyn_cast<LoadInst>(W)) {
        if (!L->isSimple()) return fail("a volatile or atomic read", W);
        std::set<Place> S;
        bool Partial = false;
        uint64_t N = DL.getTypeStoreSize(L->getType());
        for (const Place &P : In.Places)
          slots(P, N, [&](int64_t, Ptr T) {
            if (!L->getType()->isPointerTy())
              Partial = true;
            else if (ours(T.Block))
              S.insert({T.Block, T.Off, 0});
          });
        if (Partial) return fail("a pointer inside it is read as plain data", W);
        if (!S.empty()) add(L, S, In.Own);
      } else if (isa<StoreInst>(W)) {
        return fail(U.getOperandNo() == 1 ? "written to" : "a pointer into it is stored", W);
      } else if (auto *R = dyn_cast<ReturnInst>(W)) {
        Function *F = R->getFunction();
        if (In.Own && !F->hasLocalLinkage()) return fail("a pointer into it is returned to other files", W);
        Info &I = Returns[F];
        I.Places.insert(In.Places.begin(), In.Places.end());
        I.Own |= In.Own;
        for (Use &FU : F->uses()) {
          auto *CB = dyn_cast<CallBase>(FU.getUser());
          if (!CB || !CB->isCallee(&FU)) {
            if (In.Own) return fail("a pointer into it is returned from a function whose address is taken", W);
            continue;
          }
          if (I.Own || Own.count({CB, true}) || Own.count({CB, false}))
            add(CB, I.Places, I.Own || Own.count({CB, true}));
        }
      } else if (auto *CB = dyn_cast<CallBase>(W)) {
        if (!call(*CB, U, In)) return false;
      } else if (isa<Constant>(W)) {
        if (!isa<GlobalValue>(W) && W->use_empty()) continue; // left over
        return fail("another global variable points to it");
      } else
        return fail("used in an unsupported way", W);
    }
    return true;
  }
  std::set<Function *> Odr;
  bool run(int Root) {
    add(GV, {{Root, 0, 0}}, true);
    while (!Work.empty()) {
      if (Total > 5000000) return fail("too much memory to follow");
      Value *V = Work.back();
      Work.pop_back();
      if (!uses(V, Known[V])) return false;
    }
    return true;
  }
};
} // namespace

std::optional<std::string> whyMutable(GlobalVariable *GV, Function *Init, const std::vector<Block> &Mem, int Root) {
  Follow F(GV, Init, Mem);
  if (!F.run(Root)) return F.Why;
  // Another file may supply its own copy of an inline function, compiled
  // differently. Use a private copy of the code that was actually checked.
  for (Function *O : F.Odr) {
    ValueToValueMapTy Map;
    Function *C = CloneFunction(O, Map);
    C->setLinkage(GlobalValue::InternalLinkage);
    C->setComdat(nullptr);
    O->replaceUsesWithIf(C, [](Use &U) {
      auto *CB = dyn_cast<CallBase>(U.getUser());
      return CB && CB->isCallee(&U);
    });
  }
  return std::nullopt;
}
