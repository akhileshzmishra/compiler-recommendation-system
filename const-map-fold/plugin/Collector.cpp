#include <const-map-fold/plugin/AstUtil.h>
#include <const-map-fold/plugin/Collector.h>

using namespace clang;

namespace cmf {

bool Collector::TraverseDecl(Decl *declaration)
{
  if (declaration)
  {
    if (auto *context = dyn_cast<DeclContext>(declaration))
    {
      if ((isa<FunctionDecl>(declaration) || isa<CXXRecordDecl>(declaration)) && context->isDependentContext())
      {
        return true;
      }
    }
  }
  return RecursiveASTVisitor::TraverseDecl(declaration);
}

bool Collector::VisitVarDecl(VarDecl *variable)
{
  if (variable->isThisDeclarationADefinition() == VarDecl::Definition && variable->hasGlobalStorage() &&
      !variable->getType()->isDependentType() && AstUtil::isStdRecord(variable->getType(), "map") &&
      !variable->getType()->isReferenceType())
  {
    d_maps.push_back(variable);
  }
  return true;
}

bool Collector::VisitDeclRefExpr(DeclRefExpr *reference)
{
  d_references[reference->getDecl()->getCanonicalDecl()].push_back(reference);
  return true;
}

bool Collector::VisitFunctionDecl(FunctionDecl *function)
{
  if (function->doesThisDeclarationHaveABody())
  {
    d_visitedFunctions.insert(function);
  }
  return true;
}

} // namespace cmf
