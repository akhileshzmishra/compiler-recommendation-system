// Replaces one map with constant data and redirects its lookups.
#pragma once
#include "const-map-fold/plugin/MapInfo.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Module.h"
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cmf {

class Rewriter {
public:
  Rewriter(llvm::Module &M, const MapInfo &Info);

  bool run();

private:
  llvm::Module &M;
  llvm::LLVMContext &C;
  const MapInfo &Info;
  llvm::Type *I8, *I32, *I64;
  llvm::PointerType *Ptr;
  llvm::GlobalVariable *Old = nullptr, *Map = nullptr;
  llvm::Function *Index = nullptr;
  std::map<Op, llvm::Function *> Helpers;

  bool note(const std::string &S);

  // ------------------------------------------------------ construction code

  bool removeConstruction();

  // ---------------------------------------------------------- constant data

  llvm::Constant *at(llvm::GlobalVariable *G, uint64_t Off);
  llvm::Constant *header();
  llvm::Constant *node(int I);
  llvm::Constant *bytes(llvm::StringRef S);

  // Fields of the component placed at node offset Off.
  void emit(const Component &V, uint64_t Off, llvm::SmallVectorImpl<llvm::Constant *> &Out);

  void pad(uint64_t &At, uint64_t To, llvm::SmallVectorImpl<llvm::Constant *> &Out);

  struct Links {
    int Parent = -1, Left = -1, Right = -1;
    unsigned Depth = 0;
  };

  // Balanced tree over [Lo, Hi). Leaf depths differ by at most one.
  int link(std::vector<Links> &T, int Lo, int Hi, int Parent, unsigned Depth);

  // One constant holds the std::map object followed by its nodes. Keeping them
  // together lets LLVM prove that a node is never equal to end().
  void buildData();

  // --------------------------------------------------------------- lookups

  bool stringKey() const { return !Info.Elems.empty() && Info.Elems[0].first.K == Kind::StdString; }

  // index(key) -> element number, or -1.
  llvm::Function *index();

  // LLVM turns a dense switch into a table but a sparse one into a chain of
  // compares, which is no faster than the tree. Those get a hash table.
  bool sparse() const;

  // Collision-free hash (hash and displace), found at compile time:
  //   slot = (key*M1 + shift[key*M2 >> S2] * (key*M2)) >> S1
  // The slot gives the only element that could match; compare its key.
  bool hashLookup(llvm::IRBuilder<> &B, llvm::BasicBlock *Miss);

  llvm::BasicBlock *found(size_t I);

  // All candidates have length Len and agree on the bytes before Off. Compare
  // one integer-sized chunk at a time; the last chunk may overlap.
  llvm::BasicBlock *matchBytes(const std::vector<size_t> &Ids, size_t Len, size_t Off, llvm::BasicBlock *Miss);

  // Result of operation O once the position is known.
  llvm::Value *result(llvm::IRBuilder<> &B, Op O, llvm::Value *Pos, llvm::Type *RetTy);

  llvm::Function *helper(Op O, llvm::Type *RetTy);

  // If Key is a temporary std::string built from a literal and only used by
  // this lookup, return the literal.
  std::optional<llvm::StringRef> literalKey(llvm::Value *Key, llvm::CallBase *Lookup);

  unsigned redirectCalls();
};

} // namespace cmf
