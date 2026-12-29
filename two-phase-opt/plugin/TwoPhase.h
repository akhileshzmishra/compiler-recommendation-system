#pragma once
#include "llvm/ADT/APSInt.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/IR/InstrTypes.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct Ptr {
  int Block = 0; // 0 is null
  int64_t Off = 0;
  bool operator<(const Ptr &O) const { return std::tie(Block, Off) < std::tie(O.Block, O.Off); }
  bool operator==(const Ptr &O) const { return Block == O.Block && Off == O.Off; }
};
struct Val {
  enum K { Poison, Bits, Pointer, Agg } Kind = Poison; // Poison also stands for undef
  llvm::APInt I;
  Ptr P;
  std::vector<Val> Elts;
  static Val bits(llvm::APInt A) {
    Val V;
    V.Kind = Bits;
    V.I = std::move(A);
    return V;
  }
  static Val ptr(Ptr P) {
    Val V;
    V.Kind = Pointer;
    V.P = P;
    return V;
  }
};
struct Block {
  enum K { Null, Global, Heap, Stack, Func } Kind = Heap;
  std::vector<uint8_t> Data;
  std::vector<char> Init;      // per byte: 0 = never written
  std::map<int64_t, Ptr> Ptrs; // 8-byte slots that hold a non-null pointer
  llvm::GlobalValue *GV = nullptr;
  bool Freed = false, Writable = false;
};

// Runs LLVM IR inside the compiler. Gives up on anything it cannot model
// exactly: unknown calls, exceptions, reads of data that may change, undefined
// behaviour. A result is therefore what the real program would compute.
class Interp {
public:
  Interp(llvm::Module &M, uint64_t MaxSteps);
  int allowWrites(llvm::GlobalVariable *GV);
  std::optional<Val> run(llvm::Function *F, std::vector<Val> Args);
  std::vector<Block> Mem;
  std::vector<std::pair<llvm::Function *, Ptr>> AtExit;
  std::string Why; // reason for giving up
  uint64_t Steps = 0;

private:
  llvm::Module &M;
  const llvm::DataLayout &DL;
  uint64_t MaxSteps;
  int Depth = 0;
  std::map<llvm::GlobalValue *, int> GlobalBlock;
  bool fail(const llvm::Twine &T);
  int blockFor(llvm::GlobalValue *G);
  bool writeConst(int B, int64_t Off, llvm::Constant *C);
  bool constant(llvm::Constant *C, Val &Out);
  bool access(Ptr P, uint64_t Size, bool Write);
  bool load(Ptr P, llvm::Type *T, Val &Out);
  bool store(Ptr P, llvm::Type *T, const Val &V);
  bool copy(Ptr D, Ptr S, uint64_t N);
  bool call(llvm::CallBase &CB, std::vector<Val> &Args, Val &Out);
  bool rbInsert(bool Left, Ptr X, Ptr Parent, Ptr Header);
  bool rbStep(Ptr X, bool Fwd, Val &Out);
  bool exec(llvm::Function *F, std::vector<Val> &Args, Val &Out);
};

// Proves that nothing outside `Init` can write to, free or leak the object in
// block `Root` or any memory reachable from it. Returns a reason on failure.
std::optional<std::string> whyMutable(llvm::GlobalVariable *GV, llvm::Function *Init, const std::vector<Block> &Mem,
                                      int Root);

// Proves with Z3 that Tgt may replace Src for every input. Returns a reason on
// failure; "undecided" is a failure.
std::optional<std::string> whyNotEquivalent(llvm::Function *Src, llvm::Function *Tgt);
