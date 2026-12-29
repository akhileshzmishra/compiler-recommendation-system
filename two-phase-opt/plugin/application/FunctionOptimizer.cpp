#include <llvm/AsmParser/Parser.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Transforms/Utils/BasicBlockUtils.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Transforms/Utils/Local.h>
#include <two-phase-opt/plugin/application/AnalysisCopy.h>
#include <two-phase-opt/plugin/application/ApplyUtil.h>
#include <two-phase-opt/plugin/application/FunctionOptimizer.h>
#include <two-phase-opt/plugin/common/PluginUtil.h>
#include <two-phase-opt/plugin/interpreter/IrInterpreter.h>
#include <two-phase-opt/plugin/proof/ProofUtil.h>
using namespace llvm;

namespace airec {

namespace {

bool isIntegerUpTo64Bits(Type *Type) { return Type->isIntegerTy() && Type->getIntegerBitWidth() <= 64; }

} // namespace

BasicBlock *FunctionOptimizer::splitOffGeneralCode()
{
  BasicBlock *Entry = &d_function->getEntryBlock();
  BasicBlock *General = Entry->splitBasicBlock(Entry->getFirstNonPHIOrDbgOrAlloca(), "general");
  Entry->getTerminator()->eraseFromParent();
  return General;
}

// --- table ------------------------------------------------------------------

std::optional<std::string> FunctionOptimizer::computeAnswers(int64_t First, uint64_t Count, Type *ElementType,
                                                             std::vector<Constant *> &Answers)
{
  const uint64_t MaxStepsPerInput = 200000, MaxTotalSteps = 20000000, MinStepsWorthSaving = 12;
  Type *ReturnType = d_function->getReturnType();
  const unsigned ArgumentWidth = d_function->getArg(0)->getType()->getIntegerBitWidth();
  const AnalysisCopy Copy(d_function, d_passBuilder, d_analyses);
  uint64_t TotalSteps = 0;
  for (uint64_t Index = 0; Index < Count; Index++)
  {
    IrInterpreter Interpreter(*d_function->getParent(), MaxStepsPerInput);
    const APInt Input = APInt(64, First + Index).trunc(ArgumentWidth);
    auto Answer = Interpreter.run(Copy.function(), {RuntimeValue::fromBits(Input)});
    if (!Answer || !Answer->isBits())
    {
      const std::string &Reason = Interpreter.failureReason();
      return "for input " + std::to_string(First + int64_t(Index)) + ": " +
             (Reason.empty() ? "the result is undefined" : Reason);
    }
    TotalSteps += Interpreter.executedSteps();
    if (TotalSteps > MaxTotalSteps)
    {
      return "it takes too long to evaluate";
    }
    if (ReturnType->isIntegerTy())
    {
      Answers.push_back(ConstantInt::get(ElementType, Answer->d_bits.zext(ElementType->getIntegerBitWidth())));
    }
    else
    {
      Answers.push_back(
          ConstantFP::get(d_function->getContext(), APFloat(ReturnType->getFltSemantics(), Answer->d_bits)));
    }
  }
  if (TotalSteps / Count < MinStepsWorthSaving)
  {
    return "not worth it, the function runs only " + std::to_string(TotalSteps / Count) + " instructions";
  }
  return std::nullopt;
}

ApplyResult FunctionOptimizer::applyTable(const json::Object &Recommendation)
{
  const uint64_t MaxEntries = 65536;
  auto Low = Recommendation.getInteger("lo"), High = Recommendation.getInteger("hi");
  if (d_function->arg_size() != 1 || !isIntegerUpTo64Bits(d_function->getArg(0)->getType()))
  {
    return ApplyResult::rejected("it does not take exactly one integer");
  }
  Argument *Input = d_function->getArg(0);
  Type *ReturnType = d_function->getReturnType();
  if (!isIntegerUpTo64Bits(ReturnType) && !ReturnType->isFloatTy() && !ReturnType->isDoubleTy())
  {
    return ApplyResult::rejected("its result is not a plain number");
  }
  if (!Low || !High || *High < *Low || uint64_t(*High) - uint64_t(*Low) >= MaxEntries)
  {
    return ApplyResult::rejected("the range is missing or larger than 65536 values");
  }
  const unsigned Width = Input->getType()->getIntegerBitWidth();
  if (Width < 64)
  {
    const int64_t SignedLimit = int64_t(1) << (Width - 1);
    bool Fits = *Low < 0 ? *Low >= -SignedLimit && *High < SignedLimit : (uint64_t(*High) >> Width) == 0;
    if (!Fits)
    {
      return ApplyResult::rejected("the range does not fit the argument type");
    }
  }
  const uint64_t Count = *High - *Low + 1;
  Module &Module = *d_function->getParent();
  LLVMContext &Context = d_function->getContext();
  Type *ElementType = ReturnType;
  if (ReturnType->isIntegerTy())
  {
    ElementType = IntegerType::get(Context, Module.getDataLayout().getTypeStoreSizeInBits(ReturnType));
  }
  std::vector<Constant *> Answers;
  if (auto Reason = computeAnswers(*Low, Count, ElementType, Answers))
  {
    return ApplyResult::rejected(*Reason);
  }

  auto *TableType = ArrayType::get(ElementType, Count);
  auto *Table = new GlobalVariable(Module, TableType, true, GlobalValue::PrivateLinkage,
                                   ConstantArray::get(TableType, Answers), "airec.table");
  Table->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  BasicBlock *General = splitOffGeneralCode();
  BasicBlock *LookUp = BasicBlock::Create(Context, "table", d_function, General);
  IRBuilder<> Builder(&d_function->getEntryBlock());
  Value *Index = Builder.CreateSub(Input, ConstantInt::get(Input->getType(), *Low, true));
  const bool CoversEveryInput = Width <= 16 && Count == (uint64_t(1) << Width);
  if (CoversEveryInput)
  {
    Builder.CreateBr(LookUp);
  }
  else
  {
    Builder.CreateCondBr(Builder.CreateICmpULT(Index, ConstantInt::get(Index->getType(), Count)), LookUp, General);
  }
  Builder.SetInsertPoint(LookUp);
  Value *WideIndex = Builder.CreateZExtOrTrunc(Index, Builder.getInt64Ty());
  Value *Element = Builder.CreateInBoundsGEP(TableType, Table, {Builder.getInt64(0), WideIndex});
  Value *Answer = Builder.CreateLoad(ElementType, Element);
  Builder.CreateRet(ReturnType->isIntegerTy() ? Builder.CreateTrunc(Answer, ReturnType) : Answer);
  if (CoversEveryInput)
  {
    EliminateUnreachableBlocks(*d_function);
  }
  d_function->removeFnAttr(Attribute::Memory);
  d_analyses.invalidate(*d_function, PreservedAnalyses::none());
  return ApplyResult::applied(std::to_string(Count) + " answers computed" +
                              (CoversEveryInput ? ", covering every input" : ", other inputs still run the original"));
}

// --- rewrite ----------------------------------------------------------------

void FunctionOptimizer::takeBodyFrom(Function *Replacement)
{
  auto Linkage = d_function->getLinkage();
  Comdat *Comdat = d_function->getComdat();
  d_function->deleteBody();
  d_function->setLinkage(Linkage);
  d_function->setComdat(Comdat);
  d_function->splice(d_function->end(), Replacement);
  for (unsigned Index = 0; Index < d_function->arg_size(); Index++)
  {
    Replacement->getArg(Index)->replaceAllUsesWith(d_function->getArg(Index));
  }
  ApplyUtil::erase(Replacement, d_analyses);
  d_analyses.invalidate(*d_function, PreservedAnalyses::none());
}

ApplyResult FunctionOptimizer::applyRewrite(const json::Object &Recommendation)
{
  const double MaxCostRatio = 0.75;
  const std::string Symbol = d_function->getName().str();
  if (d_function->isVarArg())
  {
    return ApplyResult::rejected("variable arguments");
  }
  const AnalysisCopy Original(d_function, d_passBuilder, d_analyses);
  if (auto RequestDirectory = PluginUtil::getEnvironment("AIREC_REWRITE_REQUESTS"))
  {
    std::error_code Error;
    raw_fd_ostream Request(*RequestDirectory + "/" + Symbol + ".req.ll", Error);
    Request << "; idea: " << Recommendation.getString("idea").value_or("").str() << "\n";
    Original.function()->print(Request);
  }
  auto AnswerDirectory = PluginUtil::getEnvironment("AIREC_REWRITE_DIR");
  if (!AnswerDirectory)
  {
    return ApplyResult::rejected("no rewrite answers were given");
  }
  auto AnswerText = MemoryBuffer::getFile(*AnswerDirectory + "/" + Symbol + ".ll");
  if (!AnswerText)
  {
    return ApplyResult::rejected("the model gave no rewrite for it");
  }
  SMDiagnostic ParseError;
  LLVMContext &Context = d_function->getContext();
  const bool DiscardsNames = Context.shouldDiscardValueNames(); // the text parser needs names
  Context.setDiscardValueNames(false);
  auto AnswerModule = parseAssemblyString((*AnswerText)->getBuffer(), ParseError, Context);
  Context.setDiscardValueNames(DiscardsNames);
  if (!AnswerModule)
  {
    return ApplyResult::rejected(("the answer is not valid IR: " + ParseError.getMessage()).str());
  }
  Function *Candidate = AnswerModule->getFunction("candidate");
  if (!Candidate || Candidate->isDeclaration() || verifyModule(*AnswerModule) || !AnswerModule->global_empty())
  {
    return ApplyResult::rejected("the answer does not define a usable @candidate");
  }
  if (Candidate->getFunctionType() != d_function->getFunctionType())
  {
    return ApplyResult::rejected("the answer has a different signature");
  }
  for (Function &Other : *AnswerModule)
  {
    if (&Other != Candidate && !Other.isIntrinsic())
    {
      return ApplyResult::rejected("the answer calls or defines other functions");
    }
  }
  if (auto Reason = ProofUtil::whyNotEquivalent(Original.function(), Candidate))
  {
    return ApplyResult::rejected(*Reason);
  }

  // Judge both as they will look after optimisation.
  Module &Module = *d_function->getParent();
  ValueToValueMapTy ValueMap;
  for (Function &Other : *AnswerModule)
  {
    if (&Other != Candidate)
    {
      ValueMap[&Other] =
          Module.getOrInsertFunction(Other.getName(), Other.getFunctionType(), Other.getAttributes()).getCallee();
    }
  }
  Function *Replacement =
      Function::Create(d_function->getFunctionType(), GlobalValue::InternalLinkage, "airec.new", Module);
  for (unsigned Index = 0; Index < d_function->arg_size(); Index++)
  {
    ValueMap[Candidate->getArg(Index)] = Replacement->getArg(Index);
  }
  SmallVector<ReturnInst *, 4> Returns;
  CloneFunctionInto(Replacement, Candidate, ValueMap, CloneFunctionChangeType::DifferentModule, Returns);
  Replacement->setAttributes(d_function->getAttributes());
  ApplyUtil::simplify(*Replacement, d_passBuilder, d_analyses);
  const double OldCost = ApplyUtil::estimateCost(*Original.function(), d_analyses);
  const double NewCost = ApplyUtil::estimateCost(*Replacement, d_analyses);
  const std::string Costs = ApplyUtil::describeCosts(OldCost, NewCost);
  if (NewCost > MaxCostRatio * OldCost)
  {
    ApplyUtil::erase(Replacement, d_analyses);
    return ApplyResult::rejected("proven correct, but not clearly cheaper (" + Costs + ")");
  }
  takeBodyFrom(Replacement);
  return ApplyResult::applied("proven equal for every input, estimated cost " + Costs);
}

// --- specialize -------------------------------------------------------------

double FunctionOptimizer::estimateCostWith(unsigned ParameterIndex, ConstantInt *Known)
{
  ValueToValueMapTy ValueMap;
  Function *Variant = CloneFunction(d_function, ValueMap);
  Variant->setLinkage(GlobalValue::InternalLinkage);
  Variant->setComdat(nullptr);
  if (Known)
  {
    Variant->getArg(ParameterIndex)->replaceAllUsesWith(Known);
  }
  double Cost = 0;
  {
    const AnalysisCopy Copy(Variant, d_passBuilder, d_analyses);
    Cost = ApplyUtil::estimateCost(*Copy.function(), d_analyses);
  }
  ApplyUtil::erase(Variant, d_analyses);
  return Cost;
}

ApplyResult FunctionOptimizer::applySpecialize(const json::Object &Recommendation)
{
  const double MaxCostRatio = 0.8;
  auto ParameterIndex = Recommendation.getInteger("param"), Value = Recommendation.getInteger("value");
  if (auto Name = Recommendation.getString("param_name"); Name && !Name->empty())
  {
    for (Argument &Parameter : d_function->args())
    {
      if (Parameter.getName() == *Name)
      {
        ParameterIndex = Parameter.getArgNo();
      }
    }
  }
  if (!ParameterIndex || !Value || *ParameterIndex < 0 || uint64_t(*ParameterIndex) >= d_function->arg_size() ||
      !isIntegerUpTo64Bits(d_function->getArg(*ParameterIndex)->getType()))
  {
    return ApplyResult::rejected("it needs an integer parameter and a value");
  }
  if (d_function->isVarArg() || d_function->hasStructRetAttr())
  {
    return ApplyResult::rejected("an unsupported signature");
  }
  for (Argument &Parameter : d_function->args())
  {
    if (Parameter.hasPassPointeeByValueCopyAttr())
    {
      return ApplyResult::rejected("an unsupported signature");
    }
  }
  Argument *Specialized = d_function->getArg(*ParameterIndex);
  auto *Known = cast<ConstantInt>(ConstantInt::get(Specialized->getType(), *Value, true));
  if (Known->getBitWidth() < 64 && Known->getSExtValue() != *Value && int64_t(Known->getZExtValue()) != *Value)
  {
    return ApplyResult::rejected("the value does not fit the parameter type");
  }
  // Decide first whether knowing the value helps. Compared before vectorising,
  // so a gain that comes only from vectorising is missed.
  const double GeneralCost = estimateCostWith(*ParameterIndex, nullptr);
  const double FastCost = estimateCostWith(*ParameterIndex, Known);
  const std::string Costs = ApplyUtil::describeCosts(GeneralCost, FastCost);
  if (FastCost > MaxCostRatio * GeneralCost)
  {
    return ApplyResult::rejected("safe, but knowing the value does not help (estimated cost " + Costs + ")");
  }

  ValueToValueMapTy ValueMap;
  Function *FastCopy = CloneFunction(d_function, ValueMap);
  FastCopy->setLinkage(GlobalValue::InternalLinkage);
  FastCopy->setComdat(nullptr);
  FastCopy->setName(d_function->getName() + ".airec.fast");
  FastCopy->getArg(*ParameterIndex)->replaceAllUsesWith(Known);
  BasicBlock *General = splitOffGeneralCode();
  BasicBlock *Fast = BasicBlock::Create(d_function->getContext(), "fast", d_function, General);
  IRBuilder<> Builder(&d_function->getEntryBlock());
  Builder.CreateCondBr(Builder.CreateICmpEQ(Specialized, Known), Fast, General);
  Builder.SetInsertPoint(Fast);
  SmallVector<llvm::Value *> Arguments;
  for (Argument &Parameter : d_function->args())
  {
    Arguments.push_back(&Parameter);
  }
  CallInst *Call = Builder.CreateCall(FastCopy, Arguments);
  Call->setCallingConv(d_function->getCallingConv());
  Call->setAttributes(d_function->getAttributes().removeFnAttributes(d_function->getContext()));
  if (d_function->getReturnType()->isVoidTy())
  {
    Builder.CreateRetVoid();
  }
  else
  {
    Builder.CreateRet(Call);
  }
  d_analyses.invalidate(*d_function, PreservedAnalyses::none());
  return ApplyResult::applied("fast path added behind a check, estimated cost " + Costs);
}

} // namespace airec
