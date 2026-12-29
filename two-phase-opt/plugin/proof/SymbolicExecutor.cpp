// Loops are followed until Z3 proves they must have ended; there is no assumed bound.
#include <llvm/ADT/SmallString.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Operator.h>
#include <two-phase-opt/plugin/proof/SymbolicExecutor.h>
using namespace llvm;

namespace airec {

bool SymbolicExecutor::fail(const Twine &Reason)
{
  if (d_failureReason.empty())
  {
    d_failureReason = Reason.str();
  }
  return false;
}

z3::expr SymbolicExecutor::makeConstant(const APInt &Value)
{
  SmallString<32> Digits;
  Value.toStringUnsigned(Digits);
  return d_context.bv_val(Digits.c_str(), Value.getBitWidth());
}

z3::check_result SymbolicExecutor::checkSatisfiable(const z3::expr &Condition)
{
  z3::solver Solver(d_context, "QF_BV");
  Solver.set("rlimit", d_solverLimit);
  Solver.add(Condition);
  return Solver.check();
}

bool SymbolicExecutor::lookUp(const ValueMap &Values, Value *Operand, std::optional<SymbolicValue> &Result)
{
  if (auto *Literal = dyn_cast<ConstantInt>(Operand))
  {
    Result.emplace(SymbolicValue{makeConstant(Literal->getValue()), d_false});
    return true;
  }
  if (isa<PoisonValue>(Operand))
  {
    Result.emplace(SymbolicValue{d_context.bv_val(0, Operand->getType()->getIntegerBitWidth()), d_true});
    return true;
  }
  auto Found = Values.find(Operand);
  if (Found == Values.end())
  {
    return fail("an unsupported value");
  }
  Result.emplace(Found->second);
  return true;
}

z3::expr SymbolicExecutor::countOnes(z3::expr Value, unsigned Width)
{
  z3::expr Count = d_context.bv_val(0, Width);
  for (unsigned Bit = 0; Bit < Width; Bit++)
  {
    Count = Count + (Width > 1 ? z3::zext(Value.extract(Bit, Bit), Width - 1) : Value);
  }
  return Count;
}

z3::expr SymbolicExecutor::countZeros(z3::expr Value, unsigned Width, bool Leading)
{
  z3::expr Count = d_context.bv_val(Width, Width);
  for (unsigned Step = 0; Step < Width; Step++)
  {
    unsigned Bit = Leading ? Step : Width - 1 - Step;
    Count = z3::ite(Value.extract(Bit, Bit) == d_context.bv_val(1, 1),
                    d_context.bv_val(Leading ? Width - 1 - Bit : Bit, Width), Count);
  }
  return Count;
}

bool SymbolicExecutor::run(Function *Subject)
{
  std::vector<PathState> Pending;
  PathState Initial{&Subject->getEntryBlock(), nullptr, {}, d_true, d_false};
  for (unsigned Index = 0; Index < d_arguments.size(); Index++)
  {
    Initial.d_values.insert({Subject->getArg(Index), SymbolicValue{d_arguments[Index], d_false}});
  }
  Pending.push_back(Initial);
  unsigned VisitedBlocks = 0;
  while (!Pending.empty())
  {
    PathState Path = Pending.back();
    Pending.pop_back();
    if (++VisitedBlocks > 3000 || d_outcomes.size() > 600)
    {
      return fail("too many paths, or a loop that may not end");
    }
    std::vector<std::pair<Value *, SymbolicValue>> PhiValues;
    for (PHINode &Phi : Path.d_block->phis())
    {
      std::optional<SymbolicValue> Incoming;
      if (!Phi.getType()->isIntegerTy())
      {
        return fail("non-integer data");
      }
      if (!lookUp(Path.d_values, Phi.getIncomingValueForBlock(Path.d_previousBlock), Incoming))
      {
        return false;
      }
      PhiValues.push_back({&Phi, *Incoming});
    }
    auto assign = [&](Value *Target, SymbolicValue Result) {
      Result.d_value = Result.d_value.simplify();
      Result.d_isPoison = Result.d_isPoison.simplify();
      Path.d_values.erase(Target);
      Path.d_values.insert({Target, Result});
    };
    for (auto &[Phi, Incoming] : PhiValues)
    {
      assign(Phi, Incoming);
    }
    auto followBranch = [&](BasicBlock *Successor, z3::expr Condition) {
      PathState Next = Path;
      Next.d_previousBlock = Path.d_block;
      Next.d_block = Successor;
      Next.d_condition = (Path.d_condition && Condition).simplify();
      z3::check_result Reachable = checkSatisfiable(Next.d_condition && !Next.d_isUndefined);
      if (Reachable == z3::unknown)
      {
        return fail("the solver could not decide within its limit");
      }
      if (Reachable == z3::sat)
      {
        Pending.push_back(std::move(Next));
      }
      return true;
    };
    for (Instruction &Inst : *Path.d_block)
    {
      if (isa<PHINode>(Inst) || isa<DbgInfoIntrinsic>(Inst))
      {
        continue;
      }
      if (auto *Return = dyn_cast<ReturnInst>(&Inst))
      {
        std::optional<SymbolicValue> Returned;
        if (!lookUp(Path.d_values, Return->getReturnValue(), Returned))
        {
          return false;
        }
        d_outcomes.push_back({Path.d_condition, Path.d_isUndefined, Returned});
        break;
      }
      if (isa<UnreachableInst>(Inst))
      {
        d_outcomes.push_back({Path.d_condition, d_true, {}});
        break;
      }
      std::optional<SymbolicValue> First, Second, Third; // the operands
      if (auto *Branch = dyn_cast<BranchInst>(&Inst))
      {
        if (Branch->isUnconditional())
        {
          if (!followBranch(Branch->getSuccessor(0), d_true))
          {
            return false;
          }
          break;
        }
        if (!lookUp(Path.d_values, Branch->getCondition(), First))
        {
          return false;
        }
        Path.d_isUndefined = Path.d_isUndefined || First->d_isPoison;
        if (!followBranch(Branch->getSuccessor(0), First->d_value == d_context.bv_val(1, 1)) ||
            !followBranch(Branch->getSuccessor(1), First->d_value == d_context.bv_val(0, 1)))
        {
          return false;
        }
        // Keep the undefined part so that a candidate cannot hide it.
        d_outcomes.push_back({Path.d_condition && First->d_isPoison, d_true, {}});
        break;
      }
      if (auto *Switch = dyn_cast<SwitchInst>(&Inst))
      {
        if (!lookUp(Path.d_values, Switch->getCondition(), First))
        {
          return false;
        }
        Path.d_isUndefined = Path.d_isUndefined || First->d_isPoison;
        z3::expr NoCaseMatches = d_true;
        for (auto &Case : Switch->cases())
        {
          z3::expr Matches = First->d_value == makeConstant(Case.getCaseValue()->getValue());
          NoCaseMatches = NoCaseMatches && !Matches;
          if (!followBranch(Case.getCaseSuccessor(), Matches))
          {
            return false;
          }
        }
        if (!followBranch(Switch->getDefaultDest(), NoCaseMatches))
        {
          return false;
        }
        d_outcomes.push_back({Path.d_condition && First->d_isPoison, d_true, {}});
        break;
      }
      if (auto *Assume = dyn_cast<AssumeInst>(&Inst))
      {
        if (Assume->hasOperandBundles() || !lookUp(Path.d_values, Assume->getArgOperand(0), First))
        {
          return fail("an unsupported assumption");
        }
        Path.d_isUndefined = Path.d_isUndefined || First->d_isPoison || First->d_value != d_context.bv_val(1, 1);
        continue;
      }
      if (!Inst.getType()->isIntegerTy() || Inst.getType()->getIntegerBitWidth() > 64)
      {
        return fail(Twine("an unsupported operation (") + Inst.getOpcodeName() + ")");
      }
      for (Value *Operand : Inst.operands())
      {
        if (!isa<Function>(Operand) && !Operand->getType()->isIntegerTy())
        {
          return fail(Twine("an unsupported operation (") + Inst.getOpcodeName() + ")");
        }
      }
      unsigned Width = Inst.getType()->getIntegerBitWidth();
      auto lookUpOperand = [&](unsigned Index, std::optional<SymbolicValue> &Result) {
        return Inst.getNumOperands() <= Index || isa<Function>(Inst.getOperand(Index)) ||
               lookUp(Path.d_values, Inst.getOperand(Index), Result);
      };
      if (!lookUpOperand(0, First) || !lookUpOperand(1, Second) || !lookUpOperand(2, Third))
      {
        return false;
      }
      if (auto *Binary = dyn_cast<BinaryOperator>(&Inst))
      {
        z3::expr Left = First->d_value, Right = Second->d_value, Result = Left;
        z3::expr IsPoison = First->d_isPoison || Second->d_isPoison;
        bool NoSignedWrap = false, NoUnsignedWrap = false, IsExact = false;
        if (auto *Overflowing = dyn_cast<OverflowingBinaryOperator>(&Inst))
        {
          NoSignedWrap = Overflowing->hasNoSignedWrap(), NoUnsignedWrap = Overflowing->hasNoUnsignedWrap();
        }
        if (auto *PossiblyExact = dyn_cast<PossiblyExactOperator>(&Inst))
        {
          IsExact = PossiblyExact->isExact();
        }
        // Overflow is checked by redoing the operation at twice the width.
        auto checkOverflow = [&](bool Signed, auto Operation) {
          z3::expr WideLeft = Signed ? z3::sext(Left, Width) : z3::zext(Left, Width);
          z3::expr WideRight = Signed ? z3::sext(Right, Width) : z3::zext(Right, Width);
          IsPoison = IsPoison ||
                     Operation(WideLeft, WideRight) != (Signed ? z3::sext(Result, Width) : z3::zext(Result, Width));
        };
        auto applyWrapping = [&](auto Operation) {
          Result = Operation(Left, Right);
          if (NoSignedWrap)
          {
            checkOverflow(true, Operation);
          }
          if (NoUnsignedWrap)
          {
            checkOverflow(false, Operation);
          }
        };
        switch (Binary->getOpcode())
        {
        case Instruction::Add: applyWrapping([](z3::expr A, z3::expr B) { return A + B; }); break;
        case Instruction::Sub: applyWrapping([](z3::expr A, z3::expr B) { return A - B; }); break;
        case Instruction::Mul: applyWrapping([](z3::expr A, z3::expr B) { return A * B; }); break;
        case Instruction::And: Result = Left & Right; break;
        case Instruction::Or:
          Result = Left | Right;
          if (cast<PossiblyDisjointInst>(Inst).isDisjoint())
          {
            IsPoison = IsPoison || (Left & Right) != d_context.bv_val(0, Width);
          }
          break;
        case Instruction::Xor: Result = Left ^ Right; break;
        case Instruction::Shl:
          Result = z3::shl(Left, Right);
          IsPoison = IsPoison || z3::uge(Right, d_context.bv_val(Width, Width));
          if (NoSignedWrap)
          {
            IsPoison = IsPoison || z3::ashr(Result, Right) != Left;
          }
          if (NoUnsignedWrap)
          {
            IsPoison = IsPoison || z3::lshr(Result, Right) != Left;
          }
          break;
        case Instruction::LShr:
        case Instruction::AShr:
          Result = Binary->getOpcode() == Instruction::LShr ? z3::lshr(Left, Right) : z3::ashr(Left, Right);
          IsPoison = IsPoison || z3::uge(Right, d_context.bv_val(Width, Width));
          if (IsExact)
          {
            IsPoison = IsPoison || z3::shl(Result, Right) != Left;
          }
          break;
        default: {
          bool Signed = Binary->getOpcode() == Instruction::SDiv || Binary->getOpcode() == Instruction::SRem;
          Path.d_isUndefined = Path.d_isUndefined || Second->d_isPoison || Right == d_context.bv_val(0, Width);
          if (Signed)
          {
            Path.d_isUndefined = Path.d_isUndefined || First->d_isPoison ||
                                 (Left == makeConstant(APInt::getSignedMinValue(Width)) &&
                                  Right == makeConstant(APInt::getAllOnes(Width)));
          }
          switch (Binary->getOpcode())
          {
          case Instruction::UDiv: Result = z3::udiv(Left, Right); break;
          case Instruction::URem: Result = z3::urem(Left, Right); break;
          case Instruction::SDiv: Result = Left / Right; break;
          case Instruction::SRem: Result = z3::srem(Left, Right); break;
          default: return fail("an unsupported operation");
          }
          if (IsExact)
          {
            IsPoison = IsPoison || Result * Right != Left;
          }
        }
        }
        // A shift by an out-of-range amount at width 1 or 2^k still compares correctly
        // because Z3 defines it; the poison flag above already covers it.
        assign(&Inst, {Result, IsPoison});
      }
      else if (auto *Compare = dyn_cast<ICmpInst>(&Inst))
      {
        z3::expr Left = First->d_value, Right = Second->d_value, Holds = Left == Right;
        switch (Compare->getPredicate())
        {
        case ICmpInst::ICMP_EQ: break;
        case ICmpInst::ICMP_NE: Holds = Left != Right; break;
        case ICmpInst::ICMP_UGT: Holds = z3::ugt(Left, Right); break;
        case ICmpInst::ICMP_UGE: Holds = z3::uge(Left, Right); break;
        case ICmpInst::ICMP_ULT: Holds = z3::ult(Left, Right); break;
        case ICmpInst::ICMP_ULE: Holds = z3::ule(Left, Right); break;
        case ICmpInst::ICMP_SGT: Holds = Left > Right; break;
        case ICmpInst::ICMP_SGE: Holds = Left >= Right; break;
        case ICmpInst::ICMP_SLT: Holds = Left < Right; break;
        default: Holds = Left <= Right; break;
        }
        z3::expr IsPoison = First->d_isPoison || Second->d_isPoison;
        unsigned SignBit = Left.get_sort().bv_size() - 1;
        if (Compare->hasSameSign())
        {
          IsPoison = IsPoison || Left.extract(SignBit, SignBit) != Right.extract(SignBit, SignBit);
        }
        assign(&Inst, {boolToBit(Holds), IsPoison});
      }
      else if (isa<SelectInst>(Inst))
      {
        z3::expr Condition = First->d_value == d_context.bv_val(1, 1);
        assign(&Inst, {z3::ite(Condition, Second->d_value, Third->d_value),
                       First->d_isPoison || z3::ite(Condition, Second->d_isPoison, Third->d_isPoison)});
      }
      else if (isa<ZExtInst>(Inst))
      {
        unsigned SourceWidth = First->d_value.get_sort().bv_size();
        assign(&Inst,
               {z3::zext(First->d_value, Width - SourceWidth),
                Inst.hasNonNeg() ? First->d_isPoison || First->d_value.extract(SourceWidth - 1, SourceWidth - 1) ==
                                                            d_context.bv_val(1, 1)
                                 : First->d_isPoison});
      }
      else if (isa<SExtInst>(Inst))
      {
        assign(&Inst, {z3::sext(First->d_value, Width - First->d_value.get_sort().bv_size()), First->d_isPoison});
      }
      else if (auto *Truncate = dyn_cast<TruncInst>(&Inst))
      {
        unsigned SourceWidth = First->d_value.get_sort().bv_size();
        z3::expr Result = First->d_value.extract(Width - 1, 0), IsPoison = First->d_isPoison;
        if (Truncate->hasNoUnsignedWrap())
        {
          IsPoison = IsPoison || z3::zext(Result, SourceWidth - Width) != First->d_value;
        }
        if (Truncate->hasNoSignedWrap())
        {
          IsPoison = IsPoison || z3::sext(Result, SourceWidth - Width) != First->d_value;
        }
        assign(&Inst, {Result, IsPoison});
      }
      else if (auto *IntrinsicCall = dyn_cast<IntrinsicInst>(&Inst))
      {
        z3::expr Operand = First->d_value;
        // The second argument of abs, ctlz and cttz: the special case is poison.
        bool SpecialCaseIsPoison = Second && IntrinsicCall->arg_size() == 2 &&
                                   Second->d_value.get_sort().bv_size() == 1 && Width != 1 &&
                                   z3::eq(Second->d_value.simplify(), d_context.bv_val(1, 1));
        z3::expr IsPoison = First->d_isPoison || (Second ? Second->d_isPoison : d_false) ||
                            (IntrinsicCall->arg_size() > 2 && Third ? Third->d_isPoison : d_false);
        z3::expr IsZero = Operand == d_context.bv_val(0, Operand.get_sort().bv_size());
        switch (IntrinsicCall->getIntrinsicID())
        {
        case Intrinsic::ctpop: assign(&Inst, {countOnes(Operand, Width), IsPoison}); break;
        case Intrinsic::ctlz:
        case Intrinsic::cttz:
          assign(&Inst, {countZeros(Operand, Width, IntrinsicCall->getIntrinsicID() == Intrinsic::ctlz),
                         SpecialCaseIsPoison ? IsPoison || IsZero : IsPoison});
          break;
        case Intrinsic::umin:
          assign(&Inst, {z3::ite(z3::ult(Operand, Second->d_value), Operand, Second->d_value), IsPoison});
          break;
        case Intrinsic::umax:
          assign(&Inst, {z3::ite(z3::ugt(Operand, Second->d_value), Operand, Second->d_value), IsPoison});
          break;
        case Intrinsic::smin:
          assign(&Inst, {z3::ite(Operand < Second->d_value, Operand, Second->d_value), IsPoison});
          break;
        case Intrinsic::smax:
          assign(&Inst, {z3::ite(Operand > Second->d_value, Operand, Second->d_value), IsPoison});
          break;
        case Intrinsic::abs:
          assign(&Inst, {z3::ite(Operand < d_context.bv_val(0, Width), -Operand, Operand),
                         SpecialCaseIsPoison ? IsPoison || Operand == makeConstant(APInt::getSignedMinValue(Width))
                                             : IsPoison});
          break;
        case Intrinsic::bitreverse: {
          z3::expr Reversed = Operand.extract(0, 0);
          for (unsigned Bit = 1; Bit < Width; Bit++)
          {
            Reversed = z3::concat(Reversed, Operand.extract(Bit, Bit));
          }
          assign(&Inst, {Reversed, IsPoison});
          break;
        }
        case Intrinsic::bswap: {
          z3::expr Swapped = Operand.extract(7, 0);
          for (unsigned Bit = 8; Bit < Width; Bit += 8)
          {
            Swapped = z3::concat(Swapped, Operand.extract(Bit + 7, Bit));
          }
          assign(&Inst, {Swapped, IsPoison});
          break;
        }
        case Intrinsic::uadd_sat:
          assign(&Inst, {z3::ite(z3::ult(Operand + Second->d_value, Operand), makeConstant(APInt::getAllOnes(Width)),
                                 Operand + Second->d_value),
                         IsPoison});
          break;
        case Intrinsic::usub_sat:
          assign(&Inst,
                 {z3::ite(z3::ult(Operand, Second->d_value), d_context.bv_val(0, Width), Operand - Second->d_value),
                  IsPoison});
          break;
        case Intrinsic::fshl:
        case Intrinsic::fshr: {
          z3::expr Amount = z3::urem(Third->d_value, d_context.bv_val(Width, Width));
          z3::expr Zero = d_context.bv_val(0, Width), Remaining = d_context.bv_val(Width, Width) - Amount;
          assign(&Inst, {IntrinsicCall->getIntrinsicID() == Intrinsic::fshl
                             ? z3::ite(Amount == Zero, Operand,
                                       z3::shl(Operand, Amount) | z3::lshr(Second->d_value, Remaining))
                             : z3::ite(Amount == Zero, Second->d_value,
                                       z3::lshr(Second->d_value, Amount) | z3::shl(Operand, Remaining)),
                         IsPoison});
          break;
        }
        default: return fail("the intrinsic " + IntrinsicCall->getCalledFunction()->getName());
        }
      }
      else
      {
        return fail(Twine("an unsupported operation (") + Inst.getOpcodeName() + ")");
      }
    }
  }
  return true;
}

} // namespace airec
