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

bool isIntegerUpTo64Bits(Type *type) { return type->isIntegerTy() && type->getIntegerBitWidth() <= 64; }

} // namespace

BasicBlock *FunctionOptimizer::splitOffGeneralCode()
{
  BasicBlock *entry = &d_function->getEntryBlock();
  BasicBlock *general = entry->splitBasicBlock(entry->getFirstNonPHIOrDbgOrAlloca(), "general");
  entry->getTerminator()->eraseFromParent();
  return general;
}

// --- table ------------------------------------------------------------------

std::optional<std::string> FunctionOptimizer::computeAnswers(int64_t first, uint64_t count, Type *elementType,
                                                             std::vector<Constant *> &answers)
{
  const uint64_t maxStepsPerInput = 200000, maxTotalSteps = 20000000, minStepsWorthSaving = 12;
  Type *returnType = d_function->getReturnType();
  const unsigned argumentWidth = d_function->getArg(0)->getType()->getIntegerBitWidth();
  const AnalysisCopy copy(d_function, d_passBuilder, d_analyses);
  uint64_t totalSteps = 0;
  for (uint64_t index = 0; index < count; index++)
  {
    IrInterpreter interpreter(*d_function->getParent(), maxStepsPerInput);
    const APInt input = APInt(64, first + index).trunc(argumentWidth);
    auto answer = interpreter.run(copy.function(), {RuntimeValue::fromBits(input)});
    if (!answer || !answer->isBits())
    {
      const std::string &reason = interpreter.failureReason();
      return "for input " + std::to_string(first + int64_t(index)) + ": " +
             (reason.empty() ? "the result is undefined" : reason);
    }
    totalSteps += interpreter.executedSteps();
    if (totalSteps > maxTotalSteps)
    {
      return "it takes too long to evaluate";
    }
    if (returnType->isIntegerTy())
    {
      answers.push_back(ConstantInt::get(elementType, answer->d_bits.zext(elementType->getIntegerBitWidth())));
    }
    else
    {
      answers.push_back(
          ConstantFP::get(d_function->getContext(), APFloat(returnType->getFltSemantics(), answer->d_bits)));
    }
  }
  if (totalSteps / count < minStepsWorthSaving)
  {
    return "not worth it, the function runs only " + std::to_string(totalSteps / count) + " instructions";
  }
  return std::nullopt;
}

ApplyResult FunctionOptimizer::applyTable(const json::Object &recommendation)
{
  const uint64_t maxEntries = 65536;
  auto low = recommendation.getInteger("lo"), high = recommendation.getInteger("hi");
  if (d_function->arg_size() != 1 || !isIntegerUpTo64Bits(d_function->getArg(0)->getType()))
  {
    return ApplyResult::rejected("it does not take exactly one integer");
  }
  Argument *input = d_function->getArg(0);
  Type *returnType = d_function->getReturnType();
  if (!isIntegerUpTo64Bits(returnType) && !returnType->isFloatTy() && !returnType->isDoubleTy())
  {
    return ApplyResult::rejected("its result is not a plain number");
  }
  if (!low || !high || *high < *low || uint64_t(*high) - uint64_t(*low) >= maxEntries)
  {
    return ApplyResult::rejected("the range is missing or larger than 65536 values");
  }
  const unsigned width = input->getType()->getIntegerBitWidth();
  if (width < 64)
  {
    const int64_t signedLimit = int64_t(1) << (width - 1);
    bool fits = *low < 0 ? *low >= -signedLimit && *high < signedLimit : (uint64_t(*high) >> width) == 0;
    if (!fits)
    {
      return ApplyResult::rejected("the range does not fit the argument type");
    }
  }
  const uint64_t count = *high - *low + 1;
  Module &module = *d_function->getParent();
  LLVMContext &context = d_function->getContext();
  Type *elementType = returnType;
  if (returnType->isIntegerTy())
  {
    elementType = IntegerType::get(context, module.getDataLayout().getTypeStoreSizeInBits(returnType));
  }
  std::vector<Constant *> answers;
  if (auto reason = computeAnswers(*low, count, elementType, answers))
  {
    return ApplyResult::rejected(*reason);
  }

  auto *tableType = ArrayType::get(elementType, count);
  auto *table = new GlobalVariable(module, tableType, true, GlobalValue::PrivateLinkage,
                                   ConstantArray::get(tableType, answers), "airec.table");
  table->setUnnamedAddr(GlobalValue::UnnamedAddr::Global);
  BasicBlock *general = splitOffGeneralCode();
  BasicBlock *lookUp = BasicBlock::Create(context, "table", d_function, general);
  IRBuilder<> builder(&d_function->getEntryBlock());
  Value *index = builder.CreateSub(input, ConstantInt::get(input->getType(), *low, true));
  const bool coversEveryInput = width <= 16 && count == (uint64_t(1) << width);
  if (coversEveryInput)
  {
    builder.CreateBr(lookUp);
  }
  else
  {
    builder.CreateCondBr(builder.CreateICmpULT(index, ConstantInt::get(index->getType(), count)), lookUp, general);
  }
  builder.SetInsertPoint(lookUp);
  Value *wideIndex = builder.CreateZExtOrTrunc(index, builder.getInt64Ty());
  Value *element = builder.CreateInBoundsGEP(tableType, table, {builder.getInt64(0), wideIndex});
  Value *answer = builder.CreateLoad(elementType, element);
  builder.CreateRet(returnType->isIntegerTy() ? builder.CreateTrunc(answer, returnType) : answer);
  if (coversEveryInput)
  {
    EliminateUnreachableBlocks(*d_function);
  }
  d_function->removeFnAttr(Attribute::Memory);
  d_analyses.invalidate(*d_function, PreservedAnalyses::none());
  return ApplyResult::applied(std::to_string(count) + " answers computed" +
                              (coversEveryInput ? ", covering every input" : ", other inputs still run the original"));
}

// --- rewrite ----------------------------------------------------------------

void FunctionOptimizer::takeBodyFrom(Function *replacement)
{
  auto linkage = d_function->getLinkage();
  Comdat *comdat = d_function->getComdat();
  d_function->deleteBody();
  d_function->setLinkage(linkage);
  d_function->setComdat(comdat);
  d_function->splice(d_function->end(), replacement);
  for (unsigned index = 0; index < d_function->arg_size(); index++)
  {
    replacement->getArg(index)->replaceAllUsesWith(d_function->getArg(index));
  }
  ApplyUtil::erase(replacement, d_analyses);
  d_analyses.invalidate(*d_function, PreservedAnalyses::none());
}

ApplyResult FunctionOptimizer::applyRewrite(const json::Object &recommendation)
{
  const double maxCostRatio = 0.75;
  const std::string symbol = d_function->getName().str();
  if (d_function->isVarArg())
  {
    return ApplyResult::rejected("variable arguments");
  }
  const AnalysisCopy original(d_function, d_passBuilder, d_analyses);
  if (auto requestDirectory = PluginUtil::getEnvironment("AIREC_REWRITE_REQUESTS"))
  {
    std::error_code error;
    raw_fd_ostream request(*requestDirectory + "/" + symbol + ".req.ll", error);
    request << "; idea: " << recommendation.getString("idea").value_or("").str() << "\n";
    original.function()->print(request);
  }
  auto answerDirectory = PluginUtil::getEnvironment("AIREC_REWRITE_DIR");
  if (!answerDirectory)
  {
    return ApplyResult::rejected("no rewrite answers were given");
  }
  auto answerText = MemoryBuffer::getFile(*answerDirectory + "/" + symbol + ".ll");
  if (!answerText)
  {
    return ApplyResult::rejected("the model gave no rewrite for it");
  }
  SMDiagnostic parseError;
  LLVMContext &context = d_function->getContext();
  const bool discardsNames = context.shouldDiscardValueNames(); // the text parser needs names
  context.setDiscardValueNames(false);
  auto answerModule = parseAssemblyString((*answerText)->getBuffer(), parseError, context);
  context.setDiscardValueNames(discardsNames);
  if (!answerModule)
  {
    return ApplyResult::rejected(("the answer is not valid IR: " + parseError.getMessage()).str());
  }
  Function *candidate = answerModule->getFunction("candidate");
  if (!candidate || candidate->isDeclaration() || verifyModule(*answerModule) || !answerModule->global_empty())
  {
    return ApplyResult::rejected("the answer does not define a usable @candidate");
  }
  if (candidate->getFunctionType() != d_function->getFunctionType())
  {
    return ApplyResult::rejected("the answer has a different signature");
  }
  for (Function &other : *answerModule)
  {
    if (&other != candidate && !other.isIntrinsic())
    {
      return ApplyResult::rejected("the answer calls or defines other functions");
    }
  }
  if (auto reason = ProofUtil::whyNotEquivalent(original.function(), candidate))
  {
    return ApplyResult::rejected(*reason);
  }

  // Judge both as they will look after optimisation.
  Module &module = *d_function->getParent();
  ValueToValueMapTy valueMap;
  for (Function &other : *answerModule)
  {
    if (&other != candidate)
    {
      valueMap[&other] =
          module.getOrInsertFunction(other.getName(), other.getFunctionType(), other.getAttributes()).getCallee();
    }
  }
  Function *replacement =
      Function::Create(d_function->getFunctionType(), GlobalValue::InternalLinkage, "airec.new", module);
  for (unsigned index = 0; index < d_function->arg_size(); index++)
  {
    valueMap[candidate->getArg(index)] = replacement->getArg(index);
  }
  SmallVector<ReturnInst *, 4> returns;
  CloneFunctionInto(replacement, candidate, valueMap, CloneFunctionChangeType::DifferentModule, returns);
  replacement->setAttributes(d_function->getAttributes());
  ApplyUtil::simplify(*replacement, d_passBuilder, d_analyses);
  const double oldCost = ApplyUtil::estimateCost(*original.function(), d_analyses);
  const double newCost = ApplyUtil::estimateCost(*replacement, d_analyses);
  const std::string costs = ApplyUtil::describeCosts(oldCost, newCost);
  if (newCost > maxCostRatio * oldCost)
  {
    ApplyUtil::erase(replacement, d_analyses);
    return ApplyResult::rejected("proven correct, but not clearly cheaper (" + costs + ")");
  }
  takeBodyFrom(replacement);
  return ApplyResult::applied("proven equal for every input, estimated cost " + costs);
}

// --- specialize -------------------------------------------------------------

double FunctionOptimizer::estimateCostWith(unsigned parameterIndex, ConstantInt *known)
{
  ValueToValueMapTy valueMap;
  Function *variant = CloneFunction(d_function, valueMap);
  variant->setLinkage(GlobalValue::InternalLinkage);
  variant->setComdat(nullptr);
  if (known)
  {
    variant->getArg(parameterIndex)->replaceAllUsesWith(known);
  }
  double cost = 0;
  {
    const AnalysisCopy copy(variant, d_passBuilder, d_analyses);
    cost = ApplyUtil::estimateCost(*copy.function(), d_analyses);
  }
  ApplyUtil::erase(variant, d_analyses);
  return cost;
}

ApplyResult FunctionOptimizer::applySpecialize(const json::Object &recommendation)
{
  const double maxCostRatio = 0.8;
  auto parameterIndex = recommendation.getInteger("param"), value = recommendation.getInteger("value");
  if (auto name = recommendation.getString("param_name"); name && !name->empty())
  {
    for (Argument &parameter : d_function->args())
    {
      if (parameter.getName() == *name)
      {
        parameterIndex = parameter.getArgNo();
      }
    }
  }
  if (!parameterIndex || !value || *parameterIndex < 0 || uint64_t(*parameterIndex) >= d_function->arg_size() ||
      !isIntegerUpTo64Bits(d_function->getArg(*parameterIndex)->getType()))
  {
    return ApplyResult::rejected("it needs an integer parameter and a value");
  }
  if (d_function->isVarArg() || d_function->hasStructRetAttr())
  {
    return ApplyResult::rejected("an unsupported signature");
  }
  for (Argument &parameter : d_function->args())
  {
    if (parameter.hasPassPointeeByValueCopyAttr())
    {
      return ApplyResult::rejected("an unsupported signature");
    }
  }
  Argument *specialized = d_function->getArg(*parameterIndex);
  auto *known = cast<ConstantInt>(ConstantInt::get(specialized->getType(), *value, true));
  if (known->getBitWidth() < 64 && known->getSExtValue() != *value && int64_t(known->getZExtValue()) != *value)
  {
    return ApplyResult::rejected("the value does not fit the parameter type");
  }
  // Decide first whether knowing the value helps. Compared before vectorising,
  // so a gain that comes only from vectorising is missed.
  const double generalCost = estimateCostWith(*parameterIndex, nullptr);
  const double fastCost = estimateCostWith(*parameterIndex, known);
  const std::string costs = ApplyUtil::describeCosts(generalCost, fastCost);
  if (fastCost > maxCostRatio * generalCost)
  {
    return ApplyResult::rejected("safe, but knowing the value does not help (estimated cost " + costs + ")");
  }

  ValueToValueMapTy valueMap;
  Function *fastCopy = CloneFunction(d_function, valueMap);
  fastCopy->setLinkage(GlobalValue::InternalLinkage);
  fastCopy->setComdat(nullptr);
  fastCopy->setName(d_function->getName() + ".airec.fast");
  fastCopy->getArg(*parameterIndex)->replaceAllUsesWith(known);
  BasicBlock *general = splitOffGeneralCode();
  BasicBlock *fast = BasicBlock::Create(d_function->getContext(), "fast", d_function, general);
  IRBuilder<> builder(&d_function->getEntryBlock());
  builder.CreateCondBr(builder.CreateICmpEQ(specialized, known), fast, general);
  builder.SetInsertPoint(fast);
  SmallVector<llvm::Value *> arguments;
  for (Argument &parameter : d_function->args())
  {
    arguments.push_back(&parameter);
  }
  CallInst *call = builder.CreateCall(fastCopy, arguments);
  call->setCallingConv(d_function->getCallingConv());
  call->setAttributes(d_function->getAttributes().removeFnAttributes(d_function->getContext()));
  if (d_function->getReturnType()->isVoidTy())
  {
    builder.CreateRetVoid();
  }
  else
  {
    builder.CreateRet(call);
  }
  d_analyses.invalidate(*d_function, PreservedAnalyses::none());
  return ApplyResult::applied("fast path added behind a check, estimated cost " + costs);
}

} // namespace airec
