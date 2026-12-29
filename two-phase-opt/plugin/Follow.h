// Follows every pointer into a start-up object. Used by whyMutable in Immutable.cpp.
#pragma once
#include "two-phase-opt/plugin/TwoPhase.h"
#include "llvm/IR/InstrTypes.h"
#include <map>
#include <set>
#include <string>
#include <vector>

namespace airec {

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

class Follow {
  llvm::GlobalVariable *GV;
  llvm::Function *Init;
  const std::vector<Block> &Mem;
  const llvm::DataLayout &DL;
  std::map<llvm::Value *, Info> Known;
  std::vector<llvm::Value *> Work;
  size_t Total = 0;

public:
  std::string Why;
  Follow(llvm::GlobalVariable *GV, llvm::Function *Init, const std::vector<Block> &Mem);

  bool fail(const llvm::Twine &T, llvm::Value *V = nullptr);
  void add(llvm::Value *V, const std::set<Place> &S, bool Own);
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
  std::set<Place> allPointers();

  bool call(llvm::CallBase &CB, llvm::Use &U, const Info &In);
  std::map<llvm::Function *, Info> Returns;
  std::set<std::pair<llvm::CallBase *, bool>> Own;

  bool uses(llvm::Value *V, Info In);
  std::set<llvm::Function *> Odr;
  bool run(int Root);
};

} // namespace airec
