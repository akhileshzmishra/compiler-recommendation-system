#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/DeclTemplate.h>
#include <const-map-fold/plugin/AstUtil.h>

using namespace clang;

namespace cmf {

StringRef AstUtil::nameOf(const NamedDecl *declaration)
{
  return declaration && declaration->getIdentifier() ? declaration->getName() : StringRef();
}

bool AstUtil::isStdRecord(const CXXRecordDecl *record, StringRef name)
{
  return record && record->isInStdNamespace() && nameOf(record) == name;
}

bool AstUtil::isStdRecord(QualType type, StringRef name)
{
  return isStdRecord(type.getNonReferenceType()->getAsCXXRecordDecl(), name);
}

bool AstUtil::isStdString(QualType type, const ASTContext &context)
{
  auto *record = dyn_cast_or_null<ClassTemplateSpecializationDecl>(type.getNonReferenceType()->getAsCXXRecordDecl());
  return isStdRecord(record, "basic_string") && record->getTemplateArgs()[0].getAsType()->isCharType() &&
         isStdRecord(record->getTemplateArgs()[1].getAsType(), "char_traits") &&
         isStdRecord(record->getTemplateArgs()[2].getAsType(), "allocator") &&
         context.getTypeSize(context.getTypeDeclType(record)) == 256; // new-ABI libstdc++ layout
}

bool AstUtil::isStdFunction(const FunctionDecl *function)
{
  auto *method = dyn_cast<CXXMethodDecl>(function);
  return method ? method->getParent()->isInStdNamespace() : function->isInStdNamespace();
}

} // namespace cmf
