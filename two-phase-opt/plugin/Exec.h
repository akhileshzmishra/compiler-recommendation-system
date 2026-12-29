// Symbolic execution of one integer function. Used by whyNotEquivalent in Prove.cpp.
#pragma once
#include "llvm/ADT/APInt.h"
#include "llvm/IR/Function.h"
#include <map>
#include <optional>
#include <string>
#include <vector>
#include <z3++.h>

namespace airec {

struct Sym {
  z3::expr V, P; // value and "is poison"
};

struct End {
  z3::expr Cond, UB;
  std::optional<Sym> Ret;
};

struct Exec {
  z3::context &C;
  std::vector<z3::expr> Args;
  std::vector<End> Ends;
  std::string Why;
  unsigned Rlimit;
  z3::expr T, F;
  Exec(z3::context &C, unsigned R) : C(C), Rlimit(R), T(C.bool_val(true)), F(C.bool_val(false)) {}
  bool fail(const llvm::Twine &S);
  z3::expr b2bv(z3::expr B) { return z3::ite(B, C.bv_val(1, 1), C.bv_val(0, 1)); }
  z3::expr num(const llvm::APInt &A);

  int feasible(const z3::expr &E);
  bool get(std::map<llvm::Value *, Sym> &Env, llvm::Value *V, std::optional<Sym> &Out);
  z3::expr popcount(z3::expr X, unsigned W);
  z3::expr zeros(z3::expr X, unsigned W, bool Lead);

  bool run(llvm::Function *Fn);
};

} // namespace airec
