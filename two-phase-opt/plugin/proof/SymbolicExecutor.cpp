// Loops are followed until Z3 proves they must have ended; there is no assumed bound.
#include <llvm/ADT/SmallString.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/Operator.h>
#include <two-phase-opt/plugin/proof/SymbolicExecutor.h>
using namespace llvm;

namespace airec {

bool SymbolicExecutor::fail(const Twine &reason)
{
  if (d_failureReason.empty())
  {
    d_failureReason = reason.str();
  }
  return false;
}

z3::expr SymbolicExecutor::makeConstant(const APInt &value)
{
  SmallString<32> digits;
  value.toStringUnsigned(digits);
  return d_context.bv_val(digits.c_str(), value.getBitWidth());
}

z3::check_result SymbolicExecutor::checkSatisfiable(const z3::expr &condition)
{
  z3::solver solver(d_context, "QF_BV");
  solver.set("rlimit", d_solverLimit);
  solver.add(condition);
  return solver.check();
}

bool SymbolicExecutor::lookUp(const ValueMap &values, Value *operand, std::optional<SymbolicValue> &result)
{
  if (auto *literal = dyn_cast<ConstantInt>(operand))
  {
    result.emplace(SymbolicValue{makeConstant(literal->getValue()), d_false});
    return true;
  }
  if (isa<PoisonValue>(operand))
  {
    result.emplace(SymbolicValue{d_context.bv_val(0, operand->getType()->getIntegerBitWidth()), d_true});
    return true;
  }
  auto found = values.find(operand);
  if (found == values.end())
  {
    return fail("an unsupported value");
  }
  result.emplace(found->second);
  return true;
}

z3::expr SymbolicExecutor::countOnes(z3::expr value, unsigned width)
{
  z3::expr count = d_context.bv_val(0, width);
  for (unsigned bit = 0; bit < width; bit++)
  {
    count = count + (width > 1 ? z3::zext(value.extract(bit, bit), width - 1) : value);
  }
  return count;
}

z3::expr SymbolicExecutor::countZeros(z3::expr value, unsigned width, bool leading)
{
  z3::expr count = d_context.bv_val(width, width);
  for (unsigned step = 0; step < width; step++)
  {
    unsigned bit = leading ? step : width - 1 - step;
    count = z3::ite(value.extract(bit, bit) == d_context.bv_val(1, 1),
                    d_context.bv_val(leading ? width - 1 - bit : bit, width), count);
  }
  return count;
}

bool SymbolicExecutor::run(Function *subject)
{
  std::vector<PathState> pending;
  PathState initial{&subject->getEntryBlock(), nullptr, {}, d_true, d_false};
  for (unsigned index = 0; index < d_arguments.size(); index++)
  {
    initial.d_values.insert({subject->getArg(index), SymbolicValue{d_arguments[index], d_false}});
  }
  pending.push_back(initial);
  unsigned visitedBlocks = 0;
  while (!pending.empty())
  {
    PathState path = pending.back();
    pending.pop_back();
    if (++visitedBlocks > 3000 || d_outcomes.size() > 600)
    {
      return fail("too many paths, or a loop that may not end");
    }
    std::vector<std::pair<Value *, SymbolicValue>> phiValues;
    for (PHINode &phi : path.d_block->phis())
    {
      std::optional<SymbolicValue> incoming;
      if (!phi.getType()->isIntegerTy())
      {
        return fail("non-integer data");
      }
      if (!lookUp(path.d_values, phi.getIncomingValueForBlock(path.d_previousBlock), incoming))
      {
        return false;
      }
      phiValues.push_back({&phi, *incoming});
    }
    auto assign = [&](Value *target, SymbolicValue result) {
      result.d_value = result.d_value.simplify();
      result.d_isPoison = result.d_isPoison.simplify();
      path.d_values.erase(target);
      path.d_values.insert({target, result});
    };
    for (auto &[phi, incoming] : phiValues)
    {
      assign(phi, incoming);
    }
    auto followBranch = [&](BasicBlock *successor, z3::expr condition) {
      PathState next = path;
      next.d_previousBlock = path.d_block;
      next.d_block = successor;
      next.d_condition = (path.d_condition && condition).simplify();
      z3::check_result reachable = checkSatisfiable(next.d_condition && !next.d_isUndefined);
      if (reachable == z3::unknown)
      {
        return fail("the solver could not decide within its limit");
      }
      if (reachable == z3::sat)
      {
        pending.push_back(std::move(next));
      }
      return true;
    };
    for (Instruction &inst : *path.d_block)
    {
      if (isa<PHINode>(inst) || isa<DbgInfoIntrinsic>(inst))
      {
        continue;
      }
      if (auto *returnInst = dyn_cast<ReturnInst>(&inst))
      {
        std::optional<SymbolicValue> returned;
        if (!lookUp(path.d_values, returnInst->getReturnValue(), returned))
        {
          return false;
        }
        d_outcomes.push_back({path.d_condition, path.d_isUndefined, returned});
        break;
      }
      if (isa<UnreachableInst>(inst))
      {
        d_outcomes.push_back({path.d_condition, d_true, {}});
        break;
      }
      std::optional<SymbolicValue> first, second, third; // the operands
      if (auto *branch = dyn_cast<BranchInst>(&inst))
      {
        if (branch->isUnconditional())
        {
          if (!followBranch(branch->getSuccessor(0), d_true))
          {
            return false;
          }
          break;
        }
        if (!lookUp(path.d_values, branch->getCondition(), first))
        {
          return false;
        }
        path.d_isUndefined = path.d_isUndefined || first->d_isPoison;
        if (!followBranch(branch->getSuccessor(0), first->d_value == d_context.bv_val(1, 1)) ||
            !followBranch(branch->getSuccessor(1), first->d_value == d_context.bv_val(0, 1)))
        {
          return false;
        }
        // Keep the undefined part so that a candidate cannot hide it.
        d_outcomes.push_back({path.d_condition && first->d_isPoison, d_true, {}});
        break;
      }
      if (auto *switchInst = dyn_cast<SwitchInst>(&inst))
      {
        if (!lookUp(path.d_values, switchInst->getCondition(), first))
        {
          return false;
        }
        path.d_isUndefined = path.d_isUndefined || first->d_isPoison;
        z3::expr noCaseMatches = d_true;
        for (auto &switchCase : switchInst->cases())
        {
          z3::expr matches = first->d_value == makeConstant(switchCase.getCaseValue()->getValue());
          noCaseMatches = noCaseMatches && !matches;
          if (!followBranch(switchCase.getCaseSuccessor(), matches))
          {
            return false;
          }
        }
        if (!followBranch(switchInst->getDefaultDest(), noCaseMatches))
        {
          return false;
        }
        d_outcomes.push_back({path.d_condition && first->d_isPoison, d_true, {}});
        break;
      }
      if (auto *assume = dyn_cast<AssumeInst>(&inst))
      {
        if (assume->hasOperandBundles() || !lookUp(path.d_values, assume->getArgOperand(0), first))
        {
          return fail("an unsupported assumption");
        }
        path.d_isUndefined = path.d_isUndefined || first->d_isPoison || first->d_value != d_context.bv_val(1, 1);
        continue;
      }
      if (!inst.getType()->isIntegerTy() || inst.getType()->getIntegerBitWidth() > 64)
      {
        return fail(Twine("an unsupported operation (") + inst.getOpcodeName() + ")");
      }
      for (Value *operand : inst.operands())
      {
        if (!isa<Function>(operand) && !operand->getType()->isIntegerTy())
        {
          return fail(Twine("an unsupported operation (") + inst.getOpcodeName() + ")");
        }
      }
      unsigned width = inst.getType()->getIntegerBitWidth();
      auto lookUpOperand = [&](unsigned index, std::optional<SymbolicValue> &result) {
        return inst.getNumOperands() <= index || isa<Function>(inst.getOperand(index)) ||
               lookUp(path.d_values, inst.getOperand(index), result);
      };
      if (!lookUpOperand(0, first) || !lookUpOperand(1, second) || !lookUpOperand(2, third))
      {
        return false;
      }
      if (auto *binary = dyn_cast<BinaryOperator>(&inst))
      {
        z3::expr left = first->d_value, right = second->d_value, result = left;
        z3::expr isPoison = first->d_isPoison || second->d_isPoison;
        bool noSignedWrap = false, noUnsignedWrap = false, isExact = false;
        if (auto *overflowing = dyn_cast<OverflowingBinaryOperator>(&inst))
        {
          noSignedWrap = overflowing->hasNoSignedWrap(), noUnsignedWrap = overflowing->hasNoUnsignedWrap();
        }
        if (auto *possiblyExact = dyn_cast<PossiblyExactOperator>(&inst))
        {
          isExact = possiblyExact->isExact();
        }
        // Overflow is checked by redoing the operation at twice the width.
        auto checkOverflow = [&](bool isSigned, auto operation) {
          z3::expr wideLeft = isSigned ? z3::sext(left, width) : z3::zext(left, width);
          z3::expr wideRight = isSigned ? z3::sext(right, width) : z3::zext(right, width);
          isPoison = isPoison ||
                     operation(wideLeft, wideRight) != (isSigned ? z3::sext(result, width) : z3::zext(result, width));
        };
        auto applyWrapping = [&](auto operation) {
          result = operation(left, right);
          if (noSignedWrap)
          {
            checkOverflow(true, operation);
          }
          if (noUnsignedWrap)
          {
            checkOverflow(false, operation);
          }
        };
        switch (binary->getOpcode())
        {
        case Instruction::Add: applyWrapping([](z3::expr a, z3::expr b) { return a + b; }); break;
        case Instruction::Sub: applyWrapping([](z3::expr a, z3::expr b) { return a - b; }); break;
        case Instruction::Mul: applyWrapping([](z3::expr a, z3::expr b) { return a * b; }); break;
        case Instruction::And: result = left & right; break;
        case Instruction::Or:
          result = left | right;
          if (cast<PossiblyDisjointInst>(inst).isDisjoint())
          {
            isPoison = isPoison || (left & right) != d_context.bv_val(0, width);
          }
          break;
        case Instruction::Xor: result = left ^ right; break;
        case Instruction::Shl:
          result = z3::shl(left, right);
          isPoison = isPoison || z3::uge(right, d_context.bv_val(width, width));
          if (noSignedWrap)
          {
            isPoison = isPoison || z3::ashr(result, right) != left;
          }
          if (noUnsignedWrap)
          {
            isPoison = isPoison || z3::lshr(result, right) != left;
          }
          break;
        case Instruction::LShr:
        case Instruction::AShr:
          result = binary->getOpcode() == Instruction::LShr ? z3::lshr(left, right) : z3::ashr(left, right);
          isPoison = isPoison || z3::uge(right, d_context.bv_val(width, width));
          if (isExact)
          {
            isPoison = isPoison || z3::shl(result, right) != left;
          }
          break;
        default: {
          bool isSigned = binary->getOpcode() == Instruction::SDiv || binary->getOpcode() == Instruction::SRem;
          path.d_isUndefined = path.d_isUndefined || second->d_isPoison || right == d_context.bv_val(0, width);
          if (isSigned)
          {
            path.d_isUndefined = path.d_isUndefined || first->d_isPoison ||
                                 (left == makeConstant(APInt::getSignedMinValue(width)) &&
                                  right == makeConstant(APInt::getAllOnes(width)));
          }
          switch (binary->getOpcode())
          {
          case Instruction::UDiv: result = z3::udiv(left, right); break;
          case Instruction::URem: result = z3::urem(left, right); break;
          case Instruction::SDiv: result = left / right; break;
          case Instruction::SRem: result = z3::srem(left, right); break;
          default: return fail("an unsupported operation");
          }
          if (isExact)
          {
            isPoison = isPoison || result * right != left;
          }
        }
        }
        // A shift by an out-of-range amount at width 1 or 2^k still compares correctly
        // because Z3 defines it; the poison flag above already covers it.
        assign(&inst, {result, isPoison});
      }
      else if (auto *compare = dyn_cast<ICmpInst>(&inst))
      {
        z3::expr left = first->d_value, right = second->d_value, holds = left == right;
        switch (compare->getPredicate())
        {
        case ICmpInst::ICMP_EQ: break;
        case ICmpInst::ICMP_NE: holds = left != right; break;
        case ICmpInst::ICMP_UGT: holds = z3::ugt(left, right); break;
        case ICmpInst::ICMP_UGE: holds = z3::uge(left, right); break;
        case ICmpInst::ICMP_ULT: holds = z3::ult(left, right); break;
        case ICmpInst::ICMP_ULE: holds = z3::ule(left, right); break;
        case ICmpInst::ICMP_SGT: holds = left > right; break;
        case ICmpInst::ICMP_SGE: holds = left >= right; break;
        case ICmpInst::ICMP_SLT: holds = left < right; break;
        default: holds = left <= right; break;
        }
        z3::expr isPoison = first->d_isPoison || second->d_isPoison;
        unsigned signBit = left.get_sort().bv_size() - 1;
        if (compare->hasSameSign())
        {
          isPoison = isPoison || left.extract(signBit, signBit) != right.extract(signBit, signBit);
        }
        assign(&inst, {boolToBit(holds), isPoison});
      }
      else if (isa<SelectInst>(inst))
      {
        z3::expr condition = first->d_value == d_context.bv_val(1, 1);
        assign(&inst, {z3::ite(condition, second->d_value, third->d_value),
                       first->d_isPoison || z3::ite(condition, second->d_isPoison, third->d_isPoison)});
      }
      else if (isa<ZExtInst>(inst))
      {
        unsigned sourceWidth = first->d_value.get_sort().bv_size();
        assign(&inst,
               {z3::zext(first->d_value, width - sourceWidth),
                inst.hasNonNeg() ? first->d_isPoison || first->d_value.extract(sourceWidth - 1, sourceWidth - 1) ==
                                                            d_context.bv_val(1, 1)
                                 : first->d_isPoison});
      }
      else if (isa<SExtInst>(inst))
      {
        assign(&inst, {z3::sext(first->d_value, width - first->d_value.get_sort().bv_size()), first->d_isPoison});
      }
      else if (auto *truncate = dyn_cast<TruncInst>(&inst))
      {
        unsigned sourceWidth = first->d_value.get_sort().bv_size();
        z3::expr result = first->d_value.extract(width - 1, 0), isPoison = first->d_isPoison;
        if (truncate->hasNoUnsignedWrap())
        {
          isPoison = isPoison || z3::zext(result, sourceWidth - width) != first->d_value;
        }
        if (truncate->hasNoSignedWrap())
        {
          isPoison = isPoison || z3::sext(result, sourceWidth - width) != first->d_value;
        }
        assign(&inst, {result, isPoison});
      }
      else if (auto *intrinsicCall = dyn_cast<IntrinsicInst>(&inst))
      {
        z3::expr operand = first->d_value;
        // The second argument of abs, ctlz and cttz: the special case is poison.
        bool specialCaseIsPoison = second && intrinsicCall->arg_size() == 2 &&
                                   second->d_value.get_sort().bv_size() == 1 && width != 1 &&
                                   z3::eq(second->d_value.simplify(), d_context.bv_val(1, 1));
        z3::expr isPoison = first->d_isPoison || (second ? second->d_isPoison : d_false) ||
                            (intrinsicCall->arg_size() > 2 && third ? third->d_isPoison : d_false);
        z3::expr isZero = operand == d_context.bv_val(0, operand.get_sort().bv_size());
        switch (intrinsicCall->getIntrinsicID())
        {
        case Intrinsic::ctpop: assign(&inst, {countOnes(operand, width), isPoison}); break;
        case Intrinsic::ctlz:
        case Intrinsic::cttz:
          assign(&inst, {countZeros(operand, width, intrinsicCall->getIntrinsicID() == Intrinsic::ctlz),
                         specialCaseIsPoison ? isPoison || isZero : isPoison});
          break;
        case Intrinsic::umin:
          assign(&inst, {z3::ite(z3::ult(operand, second->d_value), operand, second->d_value), isPoison});
          break;
        case Intrinsic::umax:
          assign(&inst, {z3::ite(z3::ugt(operand, second->d_value), operand, second->d_value), isPoison});
          break;
        case Intrinsic::smin:
          assign(&inst, {z3::ite(operand < second->d_value, operand, second->d_value), isPoison});
          break;
        case Intrinsic::smax:
          assign(&inst, {z3::ite(operand > second->d_value, operand, second->d_value), isPoison});
          break;
        case Intrinsic::abs:
          assign(&inst, {z3::ite(operand < d_context.bv_val(0, width), -operand, operand),
                         specialCaseIsPoison ? isPoison || operand == makeConstant(APInt::getSignedMinValue(width))
                                             : isPoison});
          break;
        case Intrinsic::bitreverse: {
          z3::expr reversed = operand.extract(0, 0);
          for (unsigned bit = 1; bit < width; bit++)
          {
            reversed = z3::concat(reversed, operand.extract(bit, bit));
          }
          assign(&inst, {reversed, isPoison});
          break;
        }
        case Intrinsic::bswap: {
          z3::expr swapped = operand.extract(7, 0);
          for (unsigned bit = 8; bit < width; bit += 8)
          {
            swapped = z3::concat(swapped, operand.extract(bit + 7, bit));
          }
          assign(&inst, {swapped, isPoison});
          break;
        }
        case Intrinsic::uadd_sat:
          assign(&inst, {z3::ite(z3::ult(operand + second->d_value, operand), makeConstant(APInt::getAllOnes(width)),
                                 operand + second->d_value),
                         isPoison});
          break;
        case Intrinsic::usub_sat:
          assign(&inst,
                 {z3::ite(z3::ult(operand, second->d_value), d_context.bv_val(0, width), operand - second->d_value),
                  isPoison});
          break;
        case Intrinsic::fshl:
        case Intrinsic::fshr: {
          z3::expr amount = z3::urem(third->d_value, d_context.bv_val(width, width));
          z3::expr zero = d_context.bv_val(0, width), remaining = d_context.bv_val(width, width) - amount;
          assign(&inst, {intrinsicCall->getIntrinsicID() == Intrinsic::fshl
                             ? z3::ite(amount == zero, operand,
                                       z3::shl(operand, amount) | z3::lshr(second->d_value, remaining))
                             : z3::ite(amount == zero, second->d_value,
                                       z3::lshr(second->d_value, amount) | z3::shl(operand, remaining)),
                         isPoison});
          break;
        }
        default: return fail("the intrinsic " + intrinsicCall->getCalledFunction()->getName());
        }
      }
      else
      {
        return fail(Twine("an unsupported operation (") + inst.getOpcodeName() + ")");
      }
    }
  }
  return true;
}

} // namespace airec
