// Every rule is an allow-list. Anything not recognised rejects the map.
#include <cassert>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/Mangle.h>
#include <clang/AST/RecordLayout.h>
#include <clang/Basic/TargetInfo.h>
#include <const-map-fold/plugin/AstUtil.h>
#include <const-map-fold/plugin/Consumer.h>
#include <const-map-fold/plugin/ImmutabilityChecker.h>
#include <const-map-fold/plugin/InitReader.h>
#include <llvm/ADT/StringSwitch.h>

using namespace clang;

namespace cmf {

void Consumer::HandleTranslationUnit(ASTContext &context)
{
  cmf::folds.clear();
  if (d_compiler.getDiagnostics().hasErrorOccurred())
  {
    return;
  }
  const TargetInfo &target = context.getTargetInfo();
  if (target.getPointerWidth(LangAS::Default) != 64 || target.isBigEndian())
  {
    return;
  }
  Collector collector;
  collector.TraverseDecl(context.getTranslationUnitDecl());
  for (VarDecl *variable : collector.d_maps)
  {
    cmf::MapInfo info;
    SourceLocation location = variable->getLocation();
    std::string reason = examine(context, collector, variable, info, location);
    if (reason.empty())
    {
      cmf::folds.push_back(std::move(info));
    }
    else
    {
      remark(location, "'" + variable->getNameAsString() + "' left alone: " + reason);
    }
  }
}

void Consumer::remark(SourceLocation location, const std::string &message) const
{
  if (!cmf::report)
  {
    return;
  }
  auto &diagEngine = d_compiler.getDiagnostics();
  diagEngine.Report(location, diagEngine.getCustomDiagID(DiagnosticsEngine::Remark, "const-map-fold: %0")) << message;
}

std::string Consumer::examine(ASTContext &context, Collector &collector, VarDecl *variable, cmf::MapInfo &info,
                              SourceLocation &location) const
{
  assert(variable != nullptr);
  QualType mapType = variable->getType().getCanonicalType();
  if (!mapType.isConstQualified() || mapType.isVolatileQualified())
  {
    return "not const";
  }
  if (variable->getTLSKind() != VarDecl::TLS_None)
  {
    return "thread_local";
  }
  if (variable->isInline() || variable->isTemplated() || variable->getTemplateSpecializationKind() != TSK_Undeclared)
  {
    return "inline or template variable, shared with other files";
  }
  for (const Attr *attribute : variable->attrs())
  {
    if (!isa<UnusedAttr, UsedAttr>(attribute))
    {
      return "has an attribute that may affect placement or order";
    }
  }
  if (!d_trust && variable->isExternallyVisible())
  {
    return "visible to other files, which could change an element";
  }

  auto *mapClass = cast<ClassTemplateSpecializationDecl>(mapType->getAsCXXRecordDecl());
  const TemplateArgumentList &arguments = mapClass->getTemplateArgs();
  QualType keyType = arguments[0].getAsType().getCanonicalType();
  QualType valueType = arguments[1].getAsType().getCanonicalType();
  InitReader reader(context);
  if (valueType.hasQualifiers() || !reader.supported(keyType, true) || !reader.supported(valueType, false))
  {
    return "key or value type is not supported yet";
  }
  if (!comparatorOk(arguments[2].getAsType(), keyType))
  {
    return "comparator is not the built-in std::less<Key>";
  }
  if (!AstUtil::isStdRecord(arguments[3].getAsType(), "allocator"))
  {
    return "custom allocator";
  }
  if (!layout(context, mapClass, keyType, valueType, info))
  {
    return "standard library layout is not the libstdc++ one";
  }
  if (!reader.readMap(variable->getInit(), keyType, valueType, info))
  {
    return "initialiser is not a constant list";
  }
  if (!d_trust)
  {
    ImmutabilityChecker checker(context, collector);
    if (!checker.check(variable))
    {
      location = checker.d_failureLocation;
      return "cannot prove this use never changes an element";
    }
  }
  ASTNameGenerator names(context);
  info.d_name = names.getName(variable);
  info.d_isStaticLocal = variable->isStaticLocal();
  for (const CXXMethodDecl *method : mapClass->methods())
  {
    if (!method->isConst() || method->getNumParams() != 1)
    {
      continue;
    }
    auto operation = llvm::StringSwitch<int>(AstUtil::nameOf(method))
                         .Case("at", int(cmf::Op::At))
                         .Case("find", int(cmf::Op::Find))
                         .Case("count", int(cmf::Op::Count))
                         .Case("contains", int(cmf::Op::Contains))
                         .Default(-1);
    if (operation >= 0)
    {
      info.d_methods[names.getName(method)] = cmf::Op(operation);
    }
  }
  return "";
}

bool Consumer::comparatorOk(QualType comparator, QualType keyType)
{
  auto *record = dyn_cast_or_null<ClassTemplateSpecializationDecl>(comparator->getAsCXXRecordDecl());
  if (!AstUtil::isStdRecord(record, "less") || record->getSpecializationKind() != TSK_ImplicitInstantiation ||
      record->getTemplateArgs()[0].getAsType().getCanonicalType() != keyType.getUnqualifiedType())
  {
    return false;
  }
  if (!keyType->isEnumeralType())
  {
    return true;
  }
  for (const CXXMethodDecl *method : record->methods()) // an enum may overload '<'
  {
    if (method->getOverloadedOperator() == OO_Call && method->getDefinition())
    {
      if (auto *body = dyn_cast_or_null<CompoundStmt>(method->getDefinition()->getBody()); body && body->size() == 1)
      {
        if (auto *returnStatement = dyn_cast<ReturnStmt>(body->body_front()))
        {
          return isa<BinaryOperator>(returnStatement->getRetValue()->IgnoreParenImpCasts());
        }
      }
    }
  }
  return false;
}

bool Consumer::layout(ASTContext &context, const CXXRecordDecl *mapClass, QualType keyType, QualType valueType,
                      cmf::MapInfo &info)
{
  bool hasTree = llvm::any_of(mapClass->fields(), [](const FieldDecl *field) {
    return field->getName() == "_M_t" && AstUtil::isStdRecord(field->getType(), "_Rb_tree");
  });
  if (!hasTree || context.getTypeSizeInChars(context.getRecordType(mapClass)).getQuantity() != 48)
  {
    return false;
  }
  const CXXRecordDecl *pair = nullptr;
  for (const Decl *declaration : mapClass->decls())
  {
    if (auto *alias = dyn_cast<TypedefNameDecl>(declaration); alias && AstUtil::nameOf(alias) == "value_type")
    {
      pair = alias->getUnderlyingType()->getAsCXXRecordDecl();
    }
  }
  if (!AstUtil::isStdRecord(pair, "pair") || !pair->getDefinition())
  {
    return false;
  }
  pair = pair->getDefinition();
  const ASTRecordLayout &recordLayout = context.getASTRecordLayout(pair);
  for (const FieldDecl *field : pair->fields())
  {
    unsigned offset = 32 + recordLayout.getFieldOffset(field->getFieldIndex()) / 8;
    (field->getName() == "first" ? info.d_keyOffset : info.d_valueOffset) = offset;
  }
  info.d_keySize = context.getTypeSizeInChars(keyType).getQuantity();
  info.d_valueSize = context.getTypeSizeInChars(valueType).getQuantity();
  info.d_nodeSize = llvm::alignTo(32 + recordLayout.getSize().getQuantity(), 8);
  return true;
}

} // namespace cmf
