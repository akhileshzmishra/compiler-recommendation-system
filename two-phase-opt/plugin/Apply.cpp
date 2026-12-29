// Apply phase: runs on LLVM IR. Reads the recommendations that the recommend phase attached,
// and applies each one only if its own safety argument goes through:
//   freeze      run the start-up code now, prove the object never changes
//   table       run the function for every input in the range, keep the answers
//   rewrite     take new IR from the model, prove it equal with Z3
//   specialize  add a guarded fast path; the original stays behind the guard
#include "TwoPhase.h"
#include "llvm/Analysis/BlockFrequencyInfo.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Process.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Transforms/IPO/GlobalDCE.h"
#include "llvm/Transforms/IPO/GlobalOpt.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"
#include "llvm/Transforms/Utils/Cloning.h"
#include "llvm/Transforms/Utils/Local.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
using namespace llvm;

namespace {
std::optional<std::string> env(const char *N) { return sys::Process::GetEnv(N); }
void say(const Twine &What, StringRef Sym, const Twine &Msg) {
  static bool On = env("AIREC_REPORT").has_value();
  if (On) errs() << "apply: " << What << " " << Sym << ": " << Msg << "\n";
}

struct Freeze {
  WeakTrackingVH GV, Init;
};
struct State {
  PassBuilder &PB;
  std::vector<Freeze> Freezes;
  State(PassBuilder &PB) : PB(PB) {}
};

void simplify(State &S, Function &F, FunctionAnalysisManager &FAM) {
  auto FPM = S.PB.buildFunctionSimplificationPipeline(OptimizationLevel::O2, ThinOrFullLTOPhase::None);
  FAM.invalidate(F, PreservedAnalyses::none());
  auto PA = FPM.run(F, FAM);
  FAM.invalidate(F, PA);
}
// A private, simplified copy with visible callees inlined, for analysis only.
Function *scratch(State &S, Function *F, FunctionAnalysisManager &FAM) {
  ValueToValueMapTy Map;
  Function *C = CloneFunction(F, Map);
  C->setLinkage(GlobalValue::InternalLinkage);
  C->setComdat(nullptr);
  C->setName("airec.scratch");
  for (int Round = 0; Round < 8; Round++) {
    std::vector<CallBase *> Calls;
    for (BasicBlock &B : *C)
      for (Instruction &I : B)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (Function *T = CB->getCalledFunction();
              T && !T->isDeclaration() && !T->isInterposable() && T != F && T != C)
            Calls.push_back(CB);
    if (Calls.empty() || Calls.size() > 200) break;
    for (CallBase *CB : Calls) {
      InlineFunctionInfo IFI;
      InlineFunction(*CB, IFI);
    }
  }
  simplify(S, *C, FAM);
  return C;
}
void drop(Function *F, FunctionAnalysisManager &FAM) {
  FAM.clear(*F, F->getName());
  F->eraseFromParent();
}
double cost(Function &F, FunctionAnalysisManager &FAM) {
  FAM.invalidate(F, PreservedAnalyses::none());
  auto &BFI = FAM.getResult<BlockFrequencyAnalysis>(F);
  auto &TTI = FAM.getResult<TargetIRAnalysis>(F);
  double Sum = 0;
  for (BasicBlock &B : F)
    for (Instruction &I : B) {
      auto C = TTI.getInstructionCost(&I, TargetTransformInfo::TCK_SizeAndLatency);
      double D = C.isValid() ? double(C.getValue().value()) : 1;
      // LLVM rates a division like a few additions; a real one is far slower.
      if (I.isIntDivRem() && !isa<Constant>(I.getOperand(1))) D += 20;
      Sum += D * BFI.getBlockFreq(&B).getFrequency() / BFI.getEntryFreq().getFrequency();
    }
  return Sum;
}
std::string num(double D) {
  std::string S;
  raw_string_ostream(S) << format("%.1f", D);
  return S;
}

// --- table ------------------------------------------------------------------
std::optional<std::string> table(State &S, Function *F, json::Object &R, FunctionAnalysisManager &FAM,
                                 std::string &Done) {
  auto Lo = R.getInteger("lo"), Hi = R.getInteger("hi");
  if (F->arg_size() != 1 || !F->getArg(0)->getType()->isIntegerTy() ||
      F->getArg(0)->getType()->getIntegerBitWidth() > 64)
    return "it does not take exactly one integer";
  Type *RT = F->getReturnType();
  if (!(RT->isIntegerTy() && RT->getIntegerBitWidth() <= 64) && !RT->isFloatTy() && !RT->isDoubleTy())
    return "its result is not a plain number";
  if (!Lo || !Hi || *Hi < *Lo || uint64_t(*Hi) - uint64_t(*Lo) >= 65536)
    return "the range is missing or larger than 65536 values";
  unsigned W = F->getArg(0)->getType()->getIntegerBitWidth();
  bool Signed = *Lo < 0;
  if (W < 64 && (Signed ? *Lo < -(int64_t(1) << (W - 1)) || *Hi >= (int64_t(1) << (W - 1)) : uint64_t(*Hi) >> W))
    return "the range does not fit the argument type";
  uint64_t N = *Hi - *Lo + 1;
  Function *C = scratch(S, F, FAM);
  LLVMContext &Ctx = F->getContext();
  Type *ET = RT->isIntegerTy() ? IntegerType::get(Ctx, F->getParent()->getDataLayout().getTypeStoreSizeInBits(RT)) : RT;
  std::vector<Constant *> Out;
  uint64_t Steps = 0;
  std::string Why;
  for (uint64_t I = 0; I < N && Why.empty(); I++) {
    Interp In(*F->getParent(), 200000);
    auto V = In.run(C, {Val::bits(APInt(64, *Lo + I).trunc(W))});
    if (!V || V->Kind != Val::Bits) {
      Why = "for input " + std::to_string(*Lo + int64_t(I)) + ": " +
            (In.Why.empty() ? "the result is undefined" : In.Why);
      break;
    }
    Steps += In.Steps;
    if (Steps > 20000000) Why = "it takes too long to evaluate";
    Out.push_back(RT->isIntegerTy() ? (Constant *)ConstantInt::get(ET, V->I.zext(ET->getIntegerBitWidth()))
                                    : ConstantFP::get(Ctx, APFloat(RT->getFltSemantics(), V->I)));
  }
  drop(C, FAM);
  if (!Why.empty()) return Why;
  if (Steps / N < 12) return "not worth it, the function runs only " + std::to_string(Steps / N) + " instructions";
  auto *AT = ArrayType::get(ET, N);
  auto *T = new GlobalVariable(*F->getParent(), AT, true, GlobalValue::PrivateLinkage, ConstantArray::get(AT, Out),
                               "airec.table");
  T->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  BasicBlock *Old = &F->getEntryBlock();
  // Local variables must stay in the entry block.
  BasicBlock *Rest = Old->splitBasicBlock(Old->getFirstNonPHIOrDbgOrAlloca(), "general");
  Old->getTerminator()->eraseFromParent();
  BasicBlock *Fast = BasicBlock::Create(Ctx, "table", F, Rest);
  IRBuilder<> B(Old);
  Value *Idx = B.CreateSub(F->getArg(0), ConstantInt::get(F->getArg(0)->getType(), *Lo, true));
  bool All = W <= 16 && N == (uint64_t(1) << W);
  if (All)
    B.CreateBr(Fast);
  else
    B.CreateCondBr(B.CreateICmpULT(Idx, ConstantInt::get(Idx->getType(), N)), Fast, Rest);
  B.SetInsertPoint(Fast);
  Value *L = B.CreateLoad(ET, B.CreateInBoundsGEP(AT, T, {B.getInt64(0), B.CreateZExtOrTrunc(Idx, B.getInt64Ty())}));
  B.CreateRet(RT->isIntegerTy() ? B.CreateTrunc(L, RT) : L);
  if (All) EliminateUnreachableBlocks(*F);
  F->removeFnAttr(Attribute::Memory);
  FAM.invalidate(*F, PreservedAnalyses::none());
  Done = std::to_string(N) + " answers computed" +
         (All ? ", covering every input" : ", other inputs still run the original");
  return std::nullopt;
}

// --- rewrite ----------------------------------------------------------------
std::optional<std::string> rewrite(State &S, Function *F, StringRef Sym, json::Object &R, FunctionAnalysisManager &FAM,
                                   std::string &Done) {
  if (F->isVarArg()) return "variable arguments";
  Function *C = scratch(S, F, FAM);
  struct Cleanup {
    Function *C;
    FunctionAnalysisManager &FAM;
    ~Cleanup() { drop(C, FAM); }
  } Guard{C, FAM};
  if (auto Dir = env("AIREC_REWRITE_REQUESTS")) {
    std::error_code EC;
    raw_fd_ostream OS(*Dir + "/" + Sym.str() + ".req.ll", EC);
    OS << "; idea: " << R.getString("idea").value_or("").str() << "\n";
    C->print(OS);
  }
  auto Dir = env("AIREC_REWRITE_DIR");
  if (!Dir) return "no rewrite answers were given";
  auto Buf = MemoryBuffer::getFile(*Dir + "/" + Sym + ".ll");
  if (!Buf) return "the model gave no rewrite for it";
  SMDiagnostic Err;
  LLVMContext &Ctx = F->getContext();
  bool Discard = Ctx.shouldDiscardValueNames(); // the text parser needs names
  Ctx.setDiscardValueNames(false);
  auto M2 = parseAssemblyString((*Buf)->getBuffer(), Err, Ctx);
  Ctx.setDiscardValueNames(Discard);
  if (!M2) return ("the answer is not valid IR: " + Err.getMessage()).str();
  Function *N = M2->getFunction("candidate");
  if (!N || N->isDeclaration() || verifyModule(*M2) || !M2->global_empty())
    return "the answer does not define a usable @candidate";
  if (N->getFunctionType() != F->getFunctionType()) return "the answer has a different signature";
  for (Function &G : *M2)
    if (&G != N && !G.isIntrinsic()) return "the answer calls or defines other functions";
  if (auto Why = whyNotEquivalent(C, N)) return Why;
  // Judge both as they will look after optimisation.
  Module &M = *F->getParent();
  ValueToValueMapTy Map;
  for (Function &G : *M2)
    if (&G != N) Map[&G] = M.getOrInsertFunction(G.getName(), G.getFunctionType(), G.getAttributes()).getCallee();
  Function *New = Function::Create(F->getFunctionType(), GlobalValue::InternalLinkage, "airec.new", M);
  for (unsigned I = 0; I < F->arg_size(); I++) Map[N->getArg(I)] = New->getArg(I);
  SmallVector<ReturnInst *, 4> Rets;
  CloneFunctionInto(New, N, Map, CloneFunctionChangeType::DifferentModule, Rets);
  New->setAttributes(F->getAttributes());
  simplify(S, *New, FAM);
  double Old = cost(*C, FAM), Now = cost(*New, FAM);
  if (Now > 0.75 * Old) {
    drop(New, FAM);
    return "proven correct, but not clearly cheaper (" + num(Old) + " to " + num(Now) + ")";
  }
  auto Link = F->getLinkage();
  auto *CD = F->getComdat();
  F->deleteBody();
  F->setLinkage(Link);
  F->setComdat(CD);
  F->splice(F->end(), New);
  for (unsigned I = 0; I < F->arg_size(); I++) New->getArg(I)->replaceAllUsesWith(F->getArg(I));
  FAM.clear(*New, New->getName());
  New->eraseFromParent();
  FAM.invalidate(*F, PreservedAnalyses::none());
  Done = "proven equal for every input, estimated cost " + num(Old) + " to " + num(Now);
  return std::nullopt;
}

// --- specialize -------------------------------------------------------------
std::optional<std::string> specialize(State &S, Function *F, StringRef Sym, json::Object &R,
                                      FunctionAnalysisManager &FAM, std::string &Done) {
  auto P = R.getInteger("param"), V = R.getInteger("value");
  if (auto Name = R.getString("param_name"); Name && !Name->empty())
    for (Argument &A : F->args())
      if (A.getName() == *Name) P = A.getArgNo();
  if (!P || !V || *P < 0 || uint64_t(*P) >= F->arg_size() || !F->getArg(*P)->getType()->isIntegerTy() ||
      F->getArg(*P)->getType()->getIntegerBitWidth() > 64)
    return "it needs an integer parameter and a value";
  if (F->isVarArg() || F->hasStructRetAttr()) return "an unsupported signature";
  for (Argument &A : F->args())
    if (A.hasPassPointeeByValueCopyAttr()) return "an unsupported signature";
  Type *T = F->getArg(*P)->getType();
  auto *C = cast<ConstantInt>(ConstantInt::get(T, *V, true));
  if (T->getIntegerBitWidth() < 64 && C->getSExtValue() != *V && int64_t(C->getZExtValue()) != *V)
    return "the value does not fit the parameter type";
  // Decide first whether knowing the value helps. Compared before vectorising,
  // so a gain that comes only from vectorising is missed.
  auto judge = [&](bool Known) {
    ValueToValueMapTy Map;
    Function *N = CloneFunction(F, Map);
    N->setLinkage(GlobalValue::InternalLinkage);
    N->setComdat(nullptr);
    if (Known) N->getArg(*P)->replaceAllUsesWith(C);
    Function *X = scratch(S, N, FAM);
    double D = cost(*X, FAM);
    drop(X, FAM);
    drop(N, FAM);
    return D;
  };
  double Was = judge(false), Now = judge(true);
  if (Now > 0.8 * Was)
    return "safe, but knowing the value does not help (estimated cost " + num(Was) + " to " + num(Now) + ")";
  ValueToValueMapTy Map;
  Function *Fast = CloneFunction(F, Map);
  Fast->setLinkage(GlobalValue::InternalLinkage);
  Fast->setComdat(nullptr);
  Fast->setName(Sym + ".airec.fast");
  Fast->getArg(*P)->replaceAllUsesWith(C);
  BasicBlock *Old = &F->getEntryBlock();
  BasicBlock *Rest = Old->splitBasicBlock(Old->getFirstNonPHIOrDbgOrAlloca(), "general");
  Old->getTerminator()->eraseFromParent();
  BasicBlock *Hit = BasicBlock::Create(F->getContext(), "fast", F, Rest);
  IRBuilder<> B(Old);
  B.CreateCondBr(B.CreateICmpEQ(F->getArg(*P), C), Hit, Rest);
  B.SetInsertPoint(Hit);
  SmallVector<Value *> Args;
  for (Argument &A : F->args()) Args.push_back(&A);
  CallInst *Call = B.CreateCall(Fast, Args);
  Call->setCallingConv(F->getCallingConv());
  Call->setAttributes(F->getAttributes().removeFnAttributes(F->getContext()));
  if (F->getReturnType()->isVoidTy())
    B.CreateRetVoid();
  else
    B.CreateRet(Call);
  FAM.invalidate(*F, PreservedAnalyses::none());
  Done = "fast path added behind a check, estimated cost " + num(Was) + " to " + num(Now);
  return std::nullopt;
}

// --- freeze -----------------------------------------------------------------
Function *initialiserOf(GlobalVariable *GV) {
  for (Function &F : *GV->getParent()) {
    if (!F.getName().starts_with("_GLOBAL__sub_I")) continue;
    for (BasicBlock &B : F)
      for (Instruction &I : B)
        if (auto *CB = dyn_cast<CallBase>(&I))
          if (Function *T = CB->getCalledFunction();
              T && T->hasLocalLinkage() && T->hasOneUse() && T->arg_empty() && !T->isDeclaration())
            for (User *U : GV->users())
              if (auto *UI = dyn_cast<Instruction>(U); UI && UI->getFunction() == T) return T;
  }
  return nullptr;
}
std::optional<std::string> planFreeze(State &S, GlobalVariable *GV) {
  if (!GV->hasLocalLinkage()) return "other files can see it";
  if (GV->isThreadLocal()) return "each thread has its own copy";
  if (GV->isConstant()) return "it is already constant data";
  Function *I = initialiserOf(GV);
  if (!I) return "it has no start-up code of its own";
  I->addFnAttr(Attribute::NoInline); // keep it in one piece until the check
  appendToCompilerUsed(*GV->getParent(), {GV});
  S.Freezes.push_back({GV, I});
  return std::nullopt;
}
Constant *asConstant(const Block &B, ArrayRef<GlobalVariable *> New, LLVMContext &Ctx, StructType *Ty) {
  std::vector<Constant *> Parts;
  int64_t At = 0;
  auto bytes = [&](int64_t To) {
    if (To > At) Parts.push_back(ConstantDataArray::get(Ctx, ArrayRef<uint8_t>(B.Data).slice(At, To - At)));
    At = To;
  };
  for (auto &[O, P] : B.Ptrs) {
    bytes(O);
    Constant *G = New[P.Block] ? New[P.Block] : (Constant *)nullptr;
    Parts.push_back(
        ConstantExpr::getGetElementPtr(Type::getInt8Ty(Ctx), G, ConstantInt::getSigned(Type::getInt64Ty(Ctx), P.Off)));
    At = O + 8;
  }
  bytes(B.Data.size());
  return ConstantStruct::get(Ty, Parts);
}
std::optional<std::string> freeze(GlobalVariable *GV, Function *Init, std::string &Done,
                                  std::vector<Function *> &Touched) {
  Module &M = *GV->getParent();
  LLVMContext &Ctx = M.getContext();
  Interp In(M, 20000000);
  GV->removeDeadConstantUsers();
  int Root = In.allowWrites(GV);
  if (!In.run(Init, {})) return "its start-up code could not be evaluated: " + In.Why;
  auto After = In.Mem; // the finished object
  if (In.AtExit.size() > 1) return "its start-up code sets up more than one object";
  for (auto &[D, P] : In.AtExit) {
    if (!(P == Ptr{Root, 0})) return "its exit code belongs to something else";
    In.AtExit.clear();
    if (!In.run(D, {Val::ptr(P)}) || !In.AtExit.empty()) return "its destructor does more than free memory: " + In.Why;
    break;
  }
  // Collect the memory that stays reachable.
  std::vector<int> Work{Root};
  std::set<int> Live{Root};
  uint64_t Bytes = 0;
  while (!Work.empty()) {
    int B = Work.back();
    Work.pop_back();
    Bytes += After[B].Data.size();
    for (auto &[O, P] : After[B].Ptrs) {
      auto K = After[P.Block].Kind;
      if (K == Block::Stack || After[P.Block].Freed) return "it keeps a pointer to memory that is gone";
      if (K == Block::Heap && Live.insert(P.Block).second) Work.push_back(P.Block);
    }
  }
  for (size_t B = 0; B < After.size(); B++)
    if (After[B].Kind == Block::Heap && !After[B].Freed && !Live.count(B)) return "its start-up code leaks memory";
  if (Bytes > (1u << 22)) return "it is larger than 4 MB";
  if (auto Why = whyMutable(GV, Init, After, Root)) return "it may change: " + *Why;

  std::vector<GlobalVariable *> New(After.size());
  std::vector<StructType *> Types(After.size());
  std::vector<Constant *> Outside;
  Type *PT = PointerType::getUnqual(Ctx), *I8 = Type::getInt8Ty(Ctx);
  for (int B : Live) {
    std::vector<Type *> E;
    int64_t At = 0, Size = After[B].Data.size();
    for (auto &[O, P] : After[B].Ptrs) {
      if (O > At) E.push_back(ArrayType::get(I8, O - At));
      E.push_back(PT);
      At = O + 8;
    }
    if (Size > At) E.push_back(ArrayType::get(I8, Size - At));
    Types[B] = StructType::get(Ctx, E, true);
    New[B] = new GlobalVariable(M, Types[B], true, GlobalValue::InternalLinkage, nullptr,
                                B == Root ? "" : GV->getName() + ".data");
    New[B]->setAlignment(B == Root ? std::max(GV->getAlign().valueOrOne(), Align(8)) : Align(16));
  }
  for (int B : Live) { // pointers to other globals keep their original target
    Block Copy = After[B];
    std::vector<GlobalVariable *> Map = New;
    bool Fn = false;
    for (auto &[O, P] : Copy.Ptrs) {
      if (Map[P.Block]) continue;
      if (auto *G = dyn_cast_or_null<GlobalVariable>(After[P.Block].GV))
        Map[P.Block] = G;
      else
        Fn = true;
    }
    if (Fn) { // only possible before anything was replaced
      for (int L : Live) {
        New[L]->dropAllReferences();
      }
      for (int L : Live) New[L]->eraseFromParent();
      return "it holds a function pointer";
    }
    New[B]->setInitializer(asConstant(Copy, Map, Ctx, Types[B]));
  }
  std::set<Function *> Fs;
  for (User *U : GV->users()) {
    std::vector<User *> Q{U};
    while (!Q.empty()) {
      User *X = Q.back();
      Q.pop_back();
      if (auto *I = dyn_cast<Instruction>(X))
        Fs.insert(I->getFunction());
      else if (isa<ConstantExpr>(X))
        for (User *Y : X->users()) Q.push_back(Y);
    }
  }
  Fs.erase(Init);
  auto *Call = cast<CallBase>(*Init->user_begin());
  if (auto *II = dyn_cast<InvokeInst>(Call)) {
    BranchInst::Create(II->getNormalDest(), II->getIterator());
    II->getUnwindDest()->removePredecessor(II->getParent());
  }
  Call->eraseFromParent();
  Init->eraseFromParent();
  std::string Name = GV->getName().str();
  GV->replaceAllUsesWith(New[Root]);
  GV->eraseFromParent();
  New[Root]->setName(Name);
  Touched.assign(Fs.begin(), Fs.end());
  Done = std::to_string(Bytes) + " bytes in " + std::to_string(Live.size()) + " blocks became constant data";
  return std::nullopt;
}

// --- passes -----------------------------------------------------------------
struct Early : PassInfoMixin<Early> {
  std::shared_ptr<State> S;
  Early(std::shared_ptr<State> S) : S(S) {}
  static bool isRequired() { return true; }
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &MAM) {
    std::vector<std::pair<GlobalValue *, json::Object>> Recs;
    std::vector<Constant *> Keep;
    auto *Ann = M.getGlobalVariable("llvm.global.annotations");
    if (Ann && Ann->hasInitializer())
      for (Use &U : cast<ConstantArray>(Ann->getInitializer())->operands()) {
        auto *E = cast<ConstantStruct>(U.get());
        StringRef Str;
        auto *G = dyn_cast<GlobalValue>(E->getOperand(0)->stripPointerCasts());
        auto *T = dyn_cast<GlobalVariable>(E->getOperand(1)->stripPointerCasts());
        if (T && T->hasInitializer())
          if (auto *D = dyn_cast<ConstantDataSequential>(T->getInitializer()); D && D->isCString())
            Str = D->getAsCString();
        if (!G || !Str.consume_front("airec:")) {
          Keep.push_back(E);
          continue;
        }
        auto V = json::parse(Str);
        if (!V) {
          consumeError(V.takeError());
          continue;
        }
        if (auto *O = V->getAsObject()) Recs.push_back({G, *O});
      }
    if (Ann && !Recs.empty()) {
      Ann->eraseFromParent();
      if (!Keep.empty()) {
        auto *AT = ArrayType::get(Keep[0]->getType(), Keep.size());
        auto *N = new GlobalVariable(M, AT, false, GlobalValue::AppendingLinkage, ConstantArray::get(AT, Keep),
                                     "llvm.global.annotations");
        N->setSection("llvm.metadata");
      }
    }
    if (env("AIREC_TRY_ALL"))
      for (GlobalVariable &G : M.globals())
        if (G.hasLocalLinkage() && !G.isConstant() && initialiserOf(&G))
          Recs.push_back({&G, json::Object{{"kind", "freeze"}}});
    if (Recs.empty()) return PreservedAnalyses::all();
    auto &FAM = MAM.getResult<FunctionAnalysisManagerModuleProxy>(M).getManager();
    std::set<GlobalValue *> Seen;
    for (auto &[G, R] : Recs) {
      std::string Sym = G->getName().str(), Kind = R.getString("kind").value_or("").str(), Done;
      auto *F = dyn_cast<Function>(G);
      auto *GV = dyn_cast<GlobalVariable>(G);
      std::optional<std::string> Why;
      if (!Seen.insert(G).second)
        Why = "only one recommendation per symbol is supported";
      else if (F && F->isInterposable())
        Why = "another file may replace this function";
      else if (Kind == "freeze" && GV) {
        Why = planFreeze(*S, GV);
        if (!Why) continue;
      } else if (Kind == "table" && F)
        Why = table(*S, F, R, FAM, Done);
      else if (Kind == "rewrite" && F)
        Why = rewrite(*S, F, Sym, R, FAM, Done);
      else if (Kind == "specialize" && F)
        Why = specialize(*S, F, Sym, R, FAM, Done);
      else
        Why = "this kind of recommendation is not known here";
      say(Why ? "rejected" : "applied", Sym, Twine(Kind) + ", " + (Why ? *Why : Done));
    }
    return PreservedAnalyses::none();
  }
};
struct Middle : PassInfoMixin<Middle> { // after inlining, before vectorising
  std::shared_ptr<State> S;
  Middle(std::shared_ptr<State> S) : S(S) {}
  static bool isRequired() { return true; }
  PreservedAnalyses run(Module &M, ModuleAnalysisManager &MAM) {
    if (S->Freezes.empty()) return PreservedAnalyses::all();
    std::vector<Freeze> Todo = std::move(S->Freezes);
    S->Freezes.clear();
    removeFromUsedLists(M, [&](Constant *C) { return any_of(Todo, [&](Freeze &F) { return (Value *)F.GV == C; }); });
    std::set<Function *> All;
    for (Freeze &Z : Todo) {
      auto *GV = dyn_cast_or_null<GlobalVariable>(Z.GV);
      auto *Init = dyn_cast_or_null<Function>(Z.Init);
      if (!GV || !Init) continue;
      std::string Sym = GV->getName().str(), Done;
      std::vector<Function *> Touched;
      std::optional<std::string> Why =
          Init->hasOneUse() ? freeze(GV, Init, Done, Touched) : "its start-up code is used twice";
      if (Why)
        Init->removeFnAttr(Attribute::NoInline);
      else
        All.insert(Touched.begin(), Touched.end());
      say(Why ? "rejected" : "applied", Sym, "freeze, " + (Why ? *Why : Done));
    }
    MAM.invalidate(M, PreservedAnalyses::none());
    auto &FAM = MAM.getResult<FunctionAnalysisManagerModuleProxy>(M).getManager();
    for (Function &F : M)
      if (All.count(&F) && !F.isDeclaration()) simplify(*S, F, FAM);
    ModulePassManager MPM;
    MPM.addPass(GlobalOptPass());
    MPM.addPass(GlobalDCEPass());
    MPM.run(M, MAM);
    return PreservedAnalyses::none();
  }
};
} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "airec", "1", [](PassBuilder &PB) {
            auto S = std::make_shared<State>(PB);
            PB.registerPipelineStartEPCallback([S](ModulePassManager &MPM, OptimizationLevel L) {
              if (L != OptimizationLevel::O0) MPM.addPass(Early(S));
            });
            PB.registerOptimizerEarlyEPCallback([S](ModulePassManager &MPM, OptimizationLevel L, ThinOrFullLTOPhase) {
              if (L != OptimizationLevel::O0) MPM.addPass(Middle(S));
            });
          }};
}
