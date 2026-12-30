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
  Rewriter(llvm::Module &module, const MapInfo &info);

  bool run();

private:
  llvm::Module &d_module;
  llvm::LLVMContext &d_context;
  const MapInfo &d_info;
  llvm::Type *d_int8Type, *d_int32Type, *d_int64Type;
  llvm::PointerType *d_pointerType;
  llvm::GlobalVariable *d_oldMap = nullptr, *d_newMap = nullptr;
  llvm::Function *d_indexFunction = nullptr;
  std::map<Op, llvm::Function *> d_helpers;

  bool note(const std::string &message);

  // ------------------------------------------------------ construction code

  bool removeConstruction();

  // ---------------------------------------------------------- constant data

  llvm::Constant *at(llvm::GlobalVariable *global, uint64_t offset);
  llvm::Constant *header();
  llvm::Constant *node(int position);
  llvm::Constant *bytes(llvm::StringRef text);

  // Fields of the component placed at node offset `offset`.
  void emit(const Component &component, uint64_t offset, llvm::SmallVectorImpl<llvm::Constant *> &fields);

  void pad(uint64_t &offset, uint64_t target, llvm::SmallVectorImpl<llvm::Constant *> &fields);

  struct Links {
    int d_parent = -1, d_left = -1, d_right = -1;
    unsigned d_depth = 0;
  };

  // Balanced tree over [low, high). Leaf depths differ by at most one.
  int link(std::vector<Links> &links, int low, int high, int parent, unsigned depth);

  // One constant holds the std::map object followed by its nodes. Keeping them
  // together lets LLVM prove that a node is never equal to end().
  void buildData();

  // --------------------------------------------------------------- lookups

  bool stringKey() const { return !d_info.d_elements.empty() && d_info.d_elements[0].first.d_kind == Kind::StdString; }

  // index(key) -> element number, or -1.
  llvm::Function *index();

  // LLVM turns a dense switch into a table but a sparse one into a chain of
  // compares, which is no faster than the tree. Those get a hash table.
  bool sparse() const;

  // Collision-free hash (hash and displace), found at compile time:
  //   bucketHash = key * bucketMultiplier
  //   slot = (key * slotMultiplier + shift[bucketHash >> S2] * bucketHash) >> S1
  // The slot gives the only element that could match; compare its key.
  bool hashLookup(llvm::IRBuilder<> &builder, llvm::BasicBlock *miss);

  llvm::BasicBlock *found(size_t position);

  // All candidates have the same length and agree on the bytes before offset. Compare
  // one integer-sized chunk at a time; the last chunk may overlap.
  llvm::BasicBlock *matchBytes(const std::vector<size_t> &positions, size_t length, size_t offset,
                               llvm::BasicBlock *miss);

  // Result of the operation once the position is known.
  llvm::Value *result(llvm::IRBuilder<> &builder, Op operation, llvm::Value *position, llvm::Type *returnType);

  llvm::Function *helper(Op operation, llvm::Type *returnType);

  // If key is a temporary std::string built from a literal and only used by
  // this lookup, return the literal.
  std::optional<llvm::StringRef> literalKey(llvm::Value *key, llvm::CallBase *lookup);

  unsigned redirectCalls();
};

} // namespace cmf
