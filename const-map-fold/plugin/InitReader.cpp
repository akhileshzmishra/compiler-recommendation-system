#include <algorithm>
#include <clang/AST/ExprCXX.h>
#include <const-map-fold/plugin/AstUtil.h>
#include <const-map-fold/plugin/InitReader.h>
#include <llvm/Support/MathExtras.h>

using namespace clang;

namespace cmf {

const Expr *InitReader::strip(const Expr *expression)
{
  while (true)
  {
    const Expr *stripped = expression->IgnoreParens();
    if (auto *wrapper = dyn_cast<FullExpr>(stripped))
    {
      stripped = wrapper->getSubExpr();
    }
    else if (auto *wrapper = dyn_cast<MaterializeTemporaryExpr>(stripped))
    {
      stripped = wrapper->getSubExpr();
    }
    else if (auto *wrapper = dyn_cast<CXXBindTemporaryExpr>(stripped))
    {
      stripped = wrapper->getSubExpr();
    }
    else if (auto *wrapper = dyn_cast<CastExpr>(stripped);
             wrapper && (wrapper->getCastKind() == CK_NoOp || wrapper->getCastKind() == CK_ConstructorConversion))
    {
      stripped = wrapper->getSubExpr();
    }
    if (stripped == expression)
    {
      return expression;
    }
    expression = stripped;
  }
}

bool InitReader::supported(QualType type, bool isKey)
{
  type = type.getCanonicalType().getUnqualifiedType();
  if (type->isIntegralOrEnumerationType())
  {
    return !type->isBitIntType() && d_context.getTypeSize(type) <= 64;
  }
  if (AstUtil::isStdString(type, d_context))
  {
    return true;
  }
  if (isKey)
  {
    return false;
  }
  return type->isSpecificBuiltinType(BuiltinType::Float) || type->isSpecificBuiltinType(BuiltinType::Double) ||
         isCharPtr(type);
}

bool InitReader::isCharPtr(QualType type)
{
  return type->isPointerType() && type->getPointeeType()->isCharType() && type->getPointeeType().isConstQualified();
}

std::optional<Component> InitReader::fromAPValue(const APValue &value, QualType targetType)
{
  Component component;
  if (targetType->isIntegralOrEnumerationType() && value.isInt())
  {
    component.d_bits = d_context.getTypeSize(targetType);
    component.d_number =
        targetType->isBooleanType() ? value.getInt() != 0 : value.getInt().extOrTrunc(component.d_bits).getZExtValue();
    return component;
  }
  if (targetType->isRealFloatingType())
  {
    const llvm::fltSemantics &semantics = d_context.getFloatTypeSemantics(targetType);
    llvm::APFloat number(semantics);
    bool losesInfo;
    if (value.isFloat())
    {
      number = value.getFloat();
      number.convert(semantics, llvm::APFloat::rmNearestTiesToEven, &losesInfo);
    }
    else if (value.isInt())
    {
      number.convertFromAPInt(value.getInt(), value.getInt().isSigned(), llvm::APFloat::rmNearestTiesToEven);
    }
    else
    {
      return std::nullopt;
    }
    component.d_kind = d_context.getTypeSize(targetType) == 32 ? Kind::Float : Kind::Double;
    component.d_number = number.bitcastToAPInt().getZExtValue();
    return component;
  }
  if (isCharPtr(targetType) && value.isLValue())
  {
    if (value.isNullPointer())
    {
      component.d_kind = Kind::NullPtr;
      return component;
    }
    auto *base = value.getLValueBase().dyn_cast<const Expr *>();
    auto *literal = dyn_cast_or_null<StringLiteral>(base);
    if (!literal || literal->getCharByteWidth() != 1 || !value.getLValueOffset().isZero())
    {
      return std::nullopt;
    }
    component.d_kind = Kind::CStr;
    component.d_text = literal->getBytes().str();
    return component;
  }
  return std::nullopt;
}

std::optional<APValue> InitReader::evaluate(const Expr *expression)
{
  Expr::EvalResult result;
  if (expression->isValueDependent() || !expression->EvaluateAsRValue(result, d_context) || result.HasSideEffects ||
      result.HasUndefinedBehavior)
  {
    return std::nullopt;
  }
  return result.Val;
}

std::optional<Component> InitReader::read(const Expr *expression, QualType targetType)
{
  targetType = targetType.getCanonicalType().getUnqualifiedType();
  expression = strip(expression);
  if (!AstUtil::isStdString(targetType, d_context))
  {
    if (auto *literal = dyn_cast<StringLiteral>(expression))
    {
      if (!isCharPtr(targetType) || literal->getCharByteWidth() != 1)
      {
        return std::nullopt;
      }
      Component component;
      component.d_kind = Kind::CStr;
      component.d_text = literal->getBytes().str();
      return component;
    }
    auto value = evaluate(expression);
    return value ? fromAPValue(*value, targetType) : std::nullopt;
  }
  // std::string: from a const char* constant, or nested copies of one.
  Component component;
  component.d_kind = Kind::StdString;
  if (auto *construct = dyn_cast<CXXConstructExpr>(expression))
  {
    if (!AstUtil::isStdString(construct->getType(), d_context))
    {
      return std::nullopt;
    }
    if (construct->getNumArgs() == 0)
    {
      return component;
    }
    for (unsigned index = 1; index < construct->getNumArgs(); ++index)
    {
      if (!isa<CXXDefaultArgExpr>(construct->getArg(index)))
      {
        return std::nullopt;
      }
    }
    if (!construct->getConstructor()->isCopyOrMoveConstructor() &&
        !isCharPtr(construct->getConstructor()->getParamDecl(0)->getType()))
    {
      return std::nullopt;
    }
    return read(construct->getArg(0), targetType);
  }
  if (auto *decay = dyn_cast<ImplicitCastExpr>(expression); decay && decay->getCastKind() == CK_ArrayToPointerDecay)
  {
    return read(decay->getSubExpr(), targetType);
  }
  std::optional<Component> characters;
  if (isa<StringLiteral>(expression) || isCharPtr(expression->getType()))
  {
    characters = read(expression, d_context.getPointerType(d_context.CharTy.withConst()));
  }
  if (!characters || characters->d_kind != Kind::CStr)
  {
    return std::nullopt;
  }
  component.d_text = characters->d_text.substr(0, characters->d_text.find('\0')); // strlen semantics
  return component;
}

std::optional<std::pair<Component, Component>> InitReader::readPair(const Expr *expression, QualType keyType,
                                                                    QualType valueType)
{
  expression = strip(expression);
  if (!AstUtil::isStdString(keyType, d_context) && !AstUtil::isStdString(valueType, d_context))
  {
    auto value = evaluate(expression);
    if (!value || !value->isStruct() || value->getStructNumFields() != 2)
    {
      return std::nullopt;
    }
    auto key = fromAPValue(value->getStructField(0), keyType);
    auto mappedValue = fromAPValue(value->getStructField(1), valueType);
    if (!key || !mappedValue)
    {
      return std::nullopt;
    }
    return std::make_pair(*key, *mappedValue);
  }
  auto *construct = dyn_cast<CXXConstructExpr>(expression);
  if (!construct || !AstUtil::isStdRecord(construct->getType(), "pair"))
  {
    return std::nullopt;
  }
  if (construct->getNumArgs() == 1 && construct->getConstructor()->isCopyOrMoveConstructor())
  {
    return readPair(construct->getArg(0), keyType, valueType);
  }
  if (construct->getNumArgs() != 2)
  {
    return std::nullopt;
  }
  auto key = read(construct->getArg(0), keyType);
  auto mappedValue = read(construct->getArg(1), valueType);
  if (!key || !mappedValue)
  {
    return std::nullopt;
  }
  return std::make_pair(*key, *mappedValue);
}

bool InitReader::readMap(const Expr *expression, QualType keyType, QualType valueType, cmf::MapInfo &info)
{
  if (!expression)
  {
    return false;
  }
  expression = strip(expression);
  auto *construct = dyn_cast<CXXConstructExpr>(expression);
  if (!construct || !AstUtil::isStdRecord(construct->getType(), "map"))
  {
    return false;
  }
  if (construct->getNumArgs() == 1 && construct->getConstructor()->isCopyOrMoveConstructor())
  {
    return readMap(construct->getArg(0), keyType, valueType, info);
  }
  if (construct->getNumArgs() == 0)
  {
    return true;
  }
  for (unsigned index = 1; index < construct->getNumArgs(); ++index)
  {
    if (!isa<CXXDefaultArgExpr>(construct->getArg(index)))
    {
      return false;
    }
  }
  auto *listExpression = dyn_cast<CXXStdInitializerListExpr>(strip(construct->getArg(0)));
  if (!listExpression)
  {
    return false;
  }
  auto *list = dyn_cast<InitListExpr>(strip(listExpression->getSubExpr()));
  if (!list || list->hasArrayFiller())
  {
    return false;
  }
  for (const Expr *element : list->inits())
  {
    auto keyAndValue = readPair(element, keyType, valueType);
    if (!keyAndValue)
    {
      return false;
    }
    info.d_elements.push_back(*keyAndValue);
  }
  // std::map order, first duplicate wins.
  bool isSigned = keyType->isSignedIntegerOrEnumerationType();
  auto less = [&](const auto &left, const auto &right) {
    if (left.first.d_kind == Kind::StdString)
    {
      return left.first.d_text < right.first.d_text;
    }
    if (!isSigned)
    {
      return left.first.d_number < right.first.d_number;
    }
    return llvm::SignExtend64(left.first.d_number, left.first.d_bits) <
           llvm::SignExtend64(right.first.d_number, right.first.d_bits);
  };
  std::stable_sort(info.d_elements.begin(), info.d_elements.end(), less);
  info.d_elements.erase(
      std::unique(info.d_elements.begin(), info.d_elements.end(),
                  [&](const auto &left, const auto &right) { return !less(left, right) && !less(right, left); }),
      info.d_elements.end());
  return true;
}

} // namespace cmf
