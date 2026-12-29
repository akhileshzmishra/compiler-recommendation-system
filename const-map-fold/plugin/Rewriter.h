// Replaces one map with constant data and redirects its lookups.
#pragma once
#include <const-map-fold/plugin/MapInfo.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace cmf {

class Rewriter {
public:
  Rewriter(llvm::Module &m, const MapInfo &info);

  bool run();

private:
  llvm::Module &d_m;
  llvm::LLVMContext &d_c;
  const MapInfo &d_info;
  llvm::Type *d_i8, *d_i32, *d_i64;
  llvm::PointerType *d_ptr;
  llvm::GlobalVariable *d_old = nullptr, *d_map = nullptr;
  llvm::Function *d_index = nullptr;
  std::map<Op, llvm::Function *> d_helpers;

  bool note(const std::string &s);

  // ------------------------------------------------------ construction code

  bool removeConstruction();

  // ---------------------------------------------------------- constant data

  llvm::Constant *at(llvm::GlobalVariable *g, uint64_t off);
  llvm::Constant *header();
  llvm::Constant *node(int i);
  llvm::Constant *bytes(llvm::StringRef s);

  // Fields of the component placed at node offset off.
  void emit(const Component &v, uint64_t off, llvm::SmallVectorImpl<llvm::Constant *> &out);

  void pad(uint64_t &at, uint64_t to, llvm::SmallVectorImpl<llvm::Constant *> &out);

  struct Links {
    int d_parent = -1, d_left = -1, d_right = -1;
    unsigned d_depth = 0;
  };

  // Balanced tree over [lo, hi). Leaf depths differ by at most one.
  int link(std::vector<Links> &t, int lo, int hi, int parent, unsigned depth);

  // One constant holds the std::map object followed by its nodes. Keeping them
  // together lets LLVM prove that a node is never equal to end().
  void buildData();

  // --------------------------------------------------------------- lookups

  bool stringKey() const { return !d_info.d_elems.empty() && d_info.d_elems[0].first.d_k == Kind::StdString; }

  // index(key) -> element number, or -1.
  llvm::Function *index();

  // LLVM turns a dense switch into a table but a sparse one into a chain of
  // compares, which is no faster than the tree. Those get a hash table.
  bool sparse() const;

  // Collision-free hash (hash and displace), found at compile time:
  //   slot = (key*M1 + shift[key*M2 >> S2] * (key*M2)) >> S1
  // The slot gives the only element that could match; compare its key.
  bool hashLookup(llvm::IRBuilder<> &b, llvm::BasicBlock *miss);

  llvm::BasicBlock *found(size_t i);

  // All candidates have length len and agree on the bytes before off. Compare
  // one integer-sized chunk at a time; the last chunk may overlap.
  llvm::BasicBlock *matchBytes(const std::vector<size_t> &ids, size_t len, size_t off, llvm::BasicBlock *miss);

  // Result of operation o once the position is known.
  llvm::Value *result(llvm::IRBuilder<> &b, Op o, llvm::Value *pos, llvm::Type *retTy);

  llvm::Function *helper(Op o, llvm::Type *retTy);

  // If key is a temporary std::string built from a literal and only used by
  // this lookup, return the literal.
  std::optional<llvm::StringRef> literalKey(llvm::Value *key, llvm::CallBase *lookup);

  unsigned redirectCalls();
};

} // namespace cmf
