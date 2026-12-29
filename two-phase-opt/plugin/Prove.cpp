// Symbolic execution of two integer functions, compared with Z3. Loops are
// followed until Z3 proves they must have ended; there is no assumed bound.
#include "TwoPhase.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/IntrinsicInst.h"
#include <z3++.h>
using namespace llvm;

namespace {
struct Sym {
  z3::expr V, P;
}; // value and "is poison"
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
  bool fail(const Twine &S) {
    if (Why.empty()) Why = S.str();
    return false;
  }
  z3::expr b2bv(z3::expr B) { return z3::ite(B, C.bv_val(1, 1), C.bv_val(0, 1)); }
  z3::expr num(const APInt &A) {
    SmallString<32> S;
    A.toStringUnsigned(S);
    return C.bv_val(S.c_str(), A.getBitWidth());
  }

  int feasible(const z3::expr &E) { // 1 yes, 0 no, -1 undecided
    z3::solver S(C, "QF_BV");
    S.set("rlimit", Rlimit); // a step count, not a time limit, so builds repeat
    S.add(E);
    auto R = S.check();
    return R == z3::sat ? 1 : R == z3::unsat ? 0 : -1;
  }
  bool get(std::map<Value *, Sym> &Env, Value *V, std::optional<Sym> &Out) {
    if (auto *CI = dyn_cast<ConstantInt>(V)) {
      Out.emplace(Sym{num(CI->getValue()), F});
      return true;
    }
    if (isa<PoisonValue>(V)) {
      Out.emplace(Sym{C.bv_val(0, V->getType()->getIntegerBitWidth()), T});
      return true;
    }
    auto It = Env.find(V);
    if (It == Env.end()) return fail("an unsupported value");
    Out.emplace(It->second);
    return true;
  }
  z3::expr popcount(z3::expr X, unsigned W) {
    z3::expr R = C.bv_val(0, W);
    for (unsigned I = 0; I < W; I++) R = R + (W > 1 ? z3::zext(X.extract(I, I), W - 1) : X);
    return R;
  }
  z3::expr zeros(z3::expr X, unsigned W, bool Lead) {
    z3::expr R = C.bv_val(W, W);
    for (unsigned I = 0; I < W; I++) {
      unsigned B = Lead ? I : W - 1 - I;
      R = z3::ite(X.extract(B, B) == C.bv_val(1, 1), C.bv_val(Lead ? W - 1 - B : B, W), R);
    }
    return R;
  }

  bool run(Function *Fn) {
    struct State {
      BasicBlock *BB, *Prev;
      std::map<Value *, Sym> Env;
      z3::expr Cond, UB;
    };
    std::vector<State> Stack;
    State S0{&Fn->getEntryBlock(), nullptr, {}, T, F};
    for (unsigned I = 0; I < Args.size(); I++) S0.Env.insert({Fn->getArg(I), Sym{Args[I], F}});
    Stack.push_back(S0);
    unsigned Blocks = 0;
    while (!Stack.empty()) {
      State S = Stack.back();
      Stack.pop_back();
      if (++Blocks > 3000 || Ends.size() > 600) return fail("too many paths, or a loop that may not end");
      std::vector<std::pair<Value *, Sym>> Phis;
      for (PHINode &P : S.BB->phis()) {
        std::optional<Sym> V;
        if (!P.getType()->isIntegerTy()) return fail("non-integer data");
        if (!get(S.Env, P.getIncomingValueForBlock(S.Prev), V)) return false;
        Phis.push_back({&P, *V});
      }
      auto bind = [&](Value *K, Sym V) {
        V.V = V.V.simplify();
        V.P = V.P.simplify();
        S.Env.erase(K);
        S.Env.insert({K, V});
      };
      for (auto &[K, V] : Phis) bind(K, V);
      auto go = [&](BasicBlock *To, z3::expr Cond) {
        State N = S;
        N.Prev = S.BB;
        N.BB = To;
        N.Cond = (S.Cond && Cond).simplify();
        int R = feasible(N.Cond && !N.UB);
        if (R < 0) return fail("the solver could not decide within its limit");
        if (R) Stack.push_back(std::move(N));
        return true;
      };
      for (Instruction &I : *S.BB) {
        if (isa<PHINode>(I) || isa<DbgInfoIntrinsic>(I)) continue;
        if (auto *RI = dyn_cast<ReturnInst>(&I)) {
          std::optional<Sym> V;
          if (!get(S.Env, RI->getReturnValue(), V)) return false;
          Ends.push_back({S.Cond, S.UB, V});
          break;
        }
        if (isa<UnreachableInst>(I)) {
          Ends.push_back({S.Cond, T, {}});
          break;
        }
        std::optional<Sym> A, B, D;
        if (auto *Br = dyn_cast<BranchInst>(&I)) {
          if (Br->isUnconditional()) {
            if (!go(Br->getSuccessor(0), T)) return false;
            break;
          }
          if (!get(S.Env, Br->getCondition(), A)) return false;
          S.UB = S.UB || A->P;
          if (!go(Br->getSuccessor(0), A->V == C.bv_val(1, 1)) || !go(Br->getSuccessor(1), A->V == C.bv_val(0, 1)))
            return false;
          // Keep the undefined part so that a candidate cannot hide it.
          Ends.push_back({S.Cond && A->P, T, {}});
          break;
        }
        if (auto *Sw = dyn_cast<SwitchInst>(&I)) {
          if (!get(S.Env, Sw->getCondition(), A)) return false;
          S.UB = S.UB || A->P;
          z3::expr Else = T;
          for (auto &Case : Sw->cases()) {
            z3::expr Q = A->V == num(Case.getCaseValue()->getValue());
            Else = Else && !Q;
            if (!go(Case.getCaseSuccessor(), Q)) return false;
          }
          if (!go(Sw->getDefaultDest(), Else)) return false;
          Ends.push_back({S.Cond && A->P, T, {}});
          break;
        }
        if (auto *As = dyn_cast<AssumeInst>(&I)) {
          if (As->hasOperandBundles() || !get(S.Env, As->getArgOperand(0), A)) return fail("an unsupported assumption");
          S.UB = S.UB || A->P || A->V != C.bv_val(1, 1);
          continue;
        }
        if (!I.getType()->isIntegerTy() || I.getType()->getIntegerBitWidth() > 64)
          return fail(Twine("an unsupported operation (") + I.getOpcodeName() + ")");
        for (Value *Op : I.operands())
          if (!isa<Function>(Op) && !Op->getType()->isIntegerTy())
            return fail(Twine("an unsupported operation (") + I.getOpcodeName() + ")");
        unsigned W = I.getType()->getIntegerBitWidth();
        if (I.getNumOperands() > 0 && !isa<Function>(I.getOperand(0)) && !get(S.Env, I.getOperand(0), A)) return false;
        if (I.getNumOperands() > 1 && !isa<Function>(I.getOperand(1)) && !get(S.Env, I.getOperand(1), B)) return false;
        if (I.getNumOperands() > 2 && !isa<Function>(I.getOperand(2)) && !get(S.Env, I.getOperand(2), D)) return false;
        if (auto *BO = dyn_cast<BinaryOperator>(&I)) {
          z3::expr X = A->V, Y = B->V, R = X, P = A->P || B->P;
          bool NSW = false, NUW = false, Ex = false;
          if (auto *O = dyn_cast<OverflowingBinaryOperator>(&I))
            NSW = O->hasNoSignedWrap(), NUW = O->hasNoUnsignedWrap();
          if (auto *E = dyn_cast<PossiblyExactOperator>(&I)) Ex = E->isExact();
          // Overflow is checked by redoing the operation at twice the width.
          auto wide = [&](bool Sg, auto Op) {
            z3::expr XX = Sg ? z3::sext(X, W) : z3::zext(X, W), YY = Sg ? z3::sext(Y, W) : z3::zext(Y, W);
            P = P || Op(XX, YY) != (Sg ? z3::sext(R, W) : z3::zext(R, W));
          };
          auto wrap = [&](auto Op) {
            R = Op(X, Y);
            if (NSW) wide(true, Op);
            if (NUW) wide(false, Op);
          };
          switch (BO->getOpcode()) {
          case Instruction::Add: wrap([](z3::expr a, z3::expr b) { return a + b; }); break;
          case Instruction::Sub: wrap([](z3::expr a, z3::expr b) { return a - b; }); break;
          case Instruction::Mul: wrap([](z3::expr a, z3::expr b) { return a * b; }); break;
          case Instruction::And: R = X & Y; break;
          case Instruction::Or:
            R = X | Y;
            if (cast<PossiblyDisjointInst>(I).isDisjoint()) P = P || (X & Y) != C.bv_val(0, W);
            break;
          case Instruction::Xor: R = X ^ Y; break;
          case Instruction::Shl:
            R = z3::shl(X, Y);
            P = P || z3::uge(Y, C.bv_val(W, W));
            if (NSW) P = P || z3::ashr(R, Y) != X;
            if (NUW) P = P || z3::lshr(R, Y) != X;
            break;
          case Instruction::LShr:
          case Instruction::AShr:
            R = BO->getOpcode() == Instruction::LShr ? z3::lshr(X, Y) : z3::ashr(X, Y);
            P = P || z3::uge(Y, C.bv_val(W, W));
            if (Ex) P = P || z3::shl(R, Y) != X;
            break;
          default: {
            bool Sg = BO->getOpcode() == Instruction::SDiv || BO->getOpcode() == Instruction::SRem;
            S.UB = S.UB || B->P || Y == C.bv_val(0, W);
            if (Sg) S.UB = S.UB || A->P || (X == num(APInt::getSignedMinValue(W)) && Y == num(APInt::getAllOnes(W)));
            switch (BO->getOpcode()) {
            case Instruction::UDiv: R = z3::udiv(X, Y); break;
            case Instruction::URem: R = z3::urem(X, Y); break;
            case Instruction::SDiv: R = X / Y; break;
            case Instruction::SRem: R = z3::srem(X, Y); break;
            default: return fail("an unsupported operation");
            }
            if (Ex) P = P || R * Y != X;
          }
          }
          // A shift by an out-of-range amount at width 1 or 2^k still compares correctly
          // because Z3 defines it; the poison flag above already covers it.
          bind(&I, {R, P});
        } else if (auto *Cmp = dyn_cast<ICmpInst>(&I)) {
          z3::expr X = A->V, Y = B->V, Q = X == Y;
          switch (Cmp->getPredicate()) {
          case ICmpInst::ICMP_EQ: break;
          case ICmpInst::ICMP_NE: Q = X != Y; break;
          case ICmpInst::ICMP_UGT: Q = z3::ugt(X, Y); break;
          case ICmpInst::ICMP_UGE: Q = z3::uge(X, Y); break;
          case ICmpInst::ICMP_ULT: Q = z3::ult(X, Y); break;
          case ICmpInst::ICMP_ULE: Q = z3::ule(X, Y); break;
          case ICmpInst::ICMP_SGT: Q = X > Y; break;
          case ICmpInst::ICMP_SGE: Q = X >= Y; break;
          case ICmpInst::ICMP_SLT: Q = X < Y; break;
          default: Q = X <= Y; break;
          }
          z3::expr P = A->P || B->P;
          unsigned N = X.get_sort().bv_size();
          if (Cmp->hasSameSign()) P = P || X.extract(N - 1, N - 1) != Y.extract(N - 1, N - 1);
          bind(&I, {b2bv(Q), P});
        } else if (isa<SelectInst>(I)) {
          z3::expr Q = A->V == C.bv_val(1, 1);
          bind(&I, {z3::ite(Q, B->V, D->V), A->P || z3::ite(Q, B->P, D->P)});
        } else if (isa<ZExtInst>(I)) {
          unsigned N = A->V.get_sort().bv_size();
          bind(&I,
               {z3::zext(A->V, W - N), I.hasNonNeg() ? A->P || A->V.extract(N - 1, N - 1) == C.bv_val(1, 1) : A->P});
        } else if (isa<SExtInst>(I)) {
          bind(&I, {z3::sext(A->V, W - A->V.get_sort().bv_size()), A->P});
        } else if (auto *Tr = dyn_cast<TruncInst>(&I)) {
          unsigned N = A->V.get_sort().bv_size();
          z3::expr R = A->V.extract(W - 1, 0), P = A->P;
          if (Tr->hasNoUnsignedWrap()) P = P || z3::zext(R, N - W) != A->V;
          if (Tr->hasNoSignedWrap()) P = P || z3::sext(R, N - W) != A->V;
          bind(&I, {R, P});
        } else if (auto *II = dyn_cast<IntrinsicInst>(&I)) {
          auto X = [&] { return A->V; };
          bool Flag = B && II->arg_size() == 2 && B->V.get_sort().bv_size() == 1 && W != 1 &&
                      z3::eq(B->V.simplify(), C.bv_val(1, 1));
          z3::expr P = A->P || (B ? B->P : F) || (II->arg_size() > 2 && D ? D->P : F),
                   Zero = A->V == C.bv_val(0, A->V.get_sort().bv_size());
          switch (II->getIntrinsicID()) {
          case Intrinsic::ctpop: bind(&I, {popcount(X(), W), P}); break;
          case Intrinsic::ctlz:
          case Intrinsic::cttz:
            bind(&I, {zeros(X(), W, II->getIntrinsicID() == Intrinsic::ctlz), Flag ? P || Zero : P});
            break;
          case Intrinsic::umin: bind(&I, {z3::ite(z3::ult(X(), B->V), X(), B->V), P}); break;
          case Intrinsic::umax: bind(&I, {z3::ite(z3::ugt(X(), B->V), X(), B->V), P}); break;
          case Intrinsic::smin: bind(&I, {z3::ite(X() < B->V, X(), B->V), P}); break;
          case Intrinsic::smax: bind(&I, {z3::ite(X() > B->V, X(), B->V), P}); break;
          case Intrinsic::abs:
            bind(&I,
                 {z3::ite(X() < C.bv_val(0, W), -X(), X()), Flag ? P || X() == num(APInt::getSignedMinValue(W)) : P});
            break;
          case Intrinsic::bitreverse: {
            z3::expr R = X().extract(0, 0);
            for (unsigned K = 1; K < W; K++) R = z3::concat(R, X().extract(K, K));
            bind(&I, {R, P});
            break;
          }
          case Intrinsic::bswap: {
            z3::expr R = X().extract(7, 0);
            for (unsigned K = 8; K < W; K += 8) R = z3::concat(R, X().extract(K + 7, K));
            bind(&I, {R, P});
            break;
          }
          case Intrinsic::uadd_sat:
            bind(&I, {z3::ite(z3::ult(X() + B->V, X()), num(APInt::getAllOnes(W)), X() + B->V), P});
            break;
          case Intrinsic::usub_sat: bind(&I, {z3::ite(z3::ult(X(), B->V), C.bv_val(0, W), X() - B->V), P}); break;
          case Intrinsic::fshl:
          case Intrinsic::fshr: {
            z3::expr K = z3::urem(D->V, C.bv_val(W, W)), Z = C.bv_val(0, W), N = C.bv_val(W, W) - K;
            bind(&I,
                 {II->getIntrinsicID() == Intrinsic::fshl ? z3::ite(K == Z, X(), z3::shl(X(), K) | z3::lshr(B->V, N))
                                                          : z3::ite(K == Z, B->V, z3::lshr(B->V, K) | z3::shl(X(), N)),
                  P});
            break;
          }
          default: return fail("the intrinsic " + II->getCalledFunction()->getName());
          }
        } else
          return fail(Twine("an unsupported operation (") + I.getOpcodeName() + ")");
      }
    }
    return true;
  }
};
} // namespace

std::optional<std::string> whyNotEquivalent(Function *Src, Function *Tgt) {
  try {
    z3::context C;
    const unsigned Limit = 60000000;
    Exec S(C, Limit), T(C, Limit);
    for (Argument &A : Src->args()) {
      if (!A.getType()->isIntegerTy() || A.getType()->getIntegerBitWidth() > 64)
        return "it takes something other than plain integers";
      if (!A.hasAttribute(Attribute::NoUndef)) return "an argument may be uninitialised";
      S.Args.push_back(C.bv_const(("a" + std::to_string(A.getArgNo())).c_str(), A.getType()->getIntegerBitWidth()));
    }
    if (!Src->getReturnType()->isIntegerTy()) return "it returns something other than a plain integer";
    T.Args = S.Args;
    if (!S.run(Src)) return "original: " + S.Why;
    if (!T.run(Tgt)) return "replacement: " + T.Why;
    // Look for an input where the original is well defined and the replacement
    // is undefined, poison or different.
    unsigned W = Src->getReturnType()->getIntegerBitWidth();
    auto merge = [&](Exec &E, z3::expr &Ok, z3::expr &Ret) {
      z3::expr Bad = E.F;
      for (End &N : E.Ends) {
        if (N.Ret) {
          Ok = Ok || (N.Cond && !N.UB && !N.Ret->P);
          Ret = z3::ite(N.Cond, N.Ret->V, Ret);
        }
        Bad = Bad || (N.Cond && (N.Ret ? N.UB || N.Ret->P : N.UB));
      }
      Ok = Ok && !Bad;
    };
    z3::expr SOk = S.F, TOk = S.F, SR = C.bv_val(0, W), TR = SR;
    merge(S, SOk, SR);
    merge(T, TOk, TR);
    z3::solver Q(C, "QF_BV");
    Q.set("rlimit", Limit);
    Q.add(SOk && !(TOk && SR == TR));
    auto R = Q.check();
    if (R == z3::unsat) return std::nullopt;
    if (R == z3::unknown) return "the solver could not decide within its limit";
    std::string Msg = "wrong for input";
    auto M = Q.get_model();
    for (auto &A : S.Args) Msg += " " + M.eval(A, true).get_decimal_string(0);
    return Msg + ": the original returns " + M.eval(SR, true).get_decimal_string(0) + ", the replacement " +
           (M.eval(TOk, true).is_true() ? M.eval(TR, true).get_decimal_string(0) : "is undefined");
  } catch (z3::exception &E) {
    return std::string("solver error: ") + E.msg();
  }
}
