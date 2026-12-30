#include <clang/AST/Attr.h>
#include <clang/AST/DeclCXX.h>
#include <clang/Lex/Lexer.h>
#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/MD5.h>
#include <llvm/Support/MemoryBuffer.h>
#include <two-phase-opt/plugin/common/PluginUtil.h>
#include <two-phase-opt/plugin/recommendation/CallArgumentCollector.h>
#include <two-phase-opt/plugin/recommendation/DeclarationAnnotator.h>
using namespace clang;
namespace json = llvm::json;

namespace airec {

DeclarationAnnotator::DeclarationAnnotator(CompilerInstance &compiler)
    : d_compiler(compiler), d_mangler(ItaniumMangleContext::create(compiler.getASTContext(), compiler.getDiagnostics()))
{
  if (auto requestPath = PluginUtil::getEnvironment("AIREC_REQUESTS"))
  {
    std::error_code error;
    d_requestFile = std::make_unique<llvm::raw_fd_ostream>(*requestPath, error);
  }
  if (auto recommendationPath = PluginUtil::getEnvironment("AIREC_RECS"))
  {
    loadRecommendations(*recommendationPath);
  }
}

void DeclarationAnnotator::report(const llvm::Twine &message) { PluginUtil::report("recommend", message); }

void DeclarationAnnotator::loadRecommendations(const std::string &path)
{
  auto file = llvm::MemoryBuffer::getFile(path);
  if (!file)
  {
    report("no recommendation file " + path);
    return;
  }
  auto parsed = json::parse((*file)->getBuffer());
  if (!parsed)
  {
    report("recommendation file is not valid JSON, ignored: " + toString(parsed.takeError()));
    return;
  }
  const json::Array *entries = parsed->getAsArray();
  if (!entries)
  {
    return;
  }
  for (const json::Value &entry : *entries)
  {
    if (const json::Object *recommendation = entry.getAsObject())
    {
      if (auto symbol = recommendation->getString("symbol"))
      {
        d_recommendations[*symbol].push_back(*recommendation);
      }
    }
  }
}

bool DeclarationAnnotator::isSupported(const ValueDecl *declaration) const
{
  const SourceManager &sources = d_compiler.getSourceManager();
  if (declaration->isInvalidDecl() || !sources.isInMainFile(sources.getExpansionLoc(declaration->getLocation())))
  {
    return false;
  }
  if (auto *function = dyn_cast<FunctionDecl>(declaration))
  {
    return function->doesThisDeclarationHaveABody() && !function->isDependentContext() &&
           !isa<CXXConstructorDecl, CXXDestructorDecl>(function);
  }
  auto *variable = dyn_cast<VarDecl>(declaration);
  return variable && variable->hasGlobalStorage() && variable->hasInit() && !variable->getType()->isDependentType();
}

std::string DeclarationAnnotator::mangledName(const ValueDecl *declaration) const
{
  if (!d_mangler->shouldMangleDeclName(declaration))
  {
    return declaration->getName().str();
  }
  auto *function = dyn_cast<FunctionDecl>(declaration);
  std::string name;
  llvm::raw_string_ostream stream(name);
  d_mangler->mangleName(function ? GlobalDecl(function) : GlobalDecl(cast<VarDecl>(declaration)), stream);
  return name;
}

void DeclarationAnnotator::addRequest(const ValueDecl *declaration, StringRef symbol, StringRef sourceHash,
                                      StringRef source)
{
  auto *function = dyn_cast<FunctionDecl>(declaration);
  json::Object description{{"symbol", symbol.str()},
                           {"name", declaration->getQualifiedNameAsString()},
                           {"is", function ? "function" : "variable"},
                           {"type", declaration->getType().getAsString()},
                           {"source_hash", sourceHash.str()},
                           {"source", json::fixUTF8(source)}};
  if (!function)
  {
    description["const"] = declaration->getType().isConstQualified();
    description["private_to_file"] = !declaration->isExternallyVisible();
  }
  d_requests.push_back({function ? function->getCanonicalDecl() : nullptr, std::move(description)});
}

void DeclarationAnnotator::attachRecommendation(ValueDecl *declaration, const json::Object &recommendation)
{
  json::Object attached(recommendation);
  // `this` and split arguments shift positions in the IR, so the apply phase finds the parameter by name.
  auto *function = dyn_cast<FunctionDecl>(declaration);
  if (auto index = recommendation.getInteger("param");
      function && index && *index >= 0 && uint64_t(*index) < function->getNumParams())
  {
    attached["param_name"] = function->getParamDecl(*index)->getName();
  }
  std::string annotation = PluginUtil::d_annotationPrefix.str();
  llvm::raw_string_ostream(annotation) << json::Value(std::move(attached));
  declaration->addAttr(AnnotateAttr::CreateImplicit(d_compiler.getASTContext(), annotation, nullptr, 0));
}

void DeclarationAnnotator::processDeclaration(ValueDecl *declaration)
{
  const size_t hashLength = 12;
  if (!isSupported(declaration))
  {
    return;
  }
  const std::string symbol = mangledName(declaration);
  const StringRef source = Lexer::getSourceText(CharSourceRange::getTokenRange(declaration->getSourceRange()),
                                                d_compiler.getSourceManager(), d_compiler.getLangOpts());
  const std::string sourceHash =
      llvm::toHex(llvm::MD5::hash(llvm::arrayRefFromStringRef(source)), true).substr(0, hashLength);
  if (d_requestFile)
  {
    addRequest(declaration, symbol, sourceHash, source);
  }
  auto found = d_recommendations.find(symbol);
  if (found == d_recommendations.end())
  {
    return;
  }
  for (const json::Object &recommendation : found->second)
  {
    auto expectedHash = recommendation.getString("source_hash");
    if (expectedHash && *expectedHash == sourceHash)
    {
      attachRecommendation(declaration, recommendation);
    }
    else
    {
      report(symbol + ": ignored, the source changed since the recommendation was made");
    }
  }
}

void DeclarationAnnotator::visitDeclaration(Decl *declaration)
{
  if (auto *namespaceDecl = dyn_cast<NamespaceDecl>(declaration))
  {
    for (Decl *member : namespaceDecl->decls())
    {
      visitDeclaration(member);
    }
  }
  else if (isa<FunctionDecl, VarDecl>(declaration))
  {
    processDeclaration(cast<ValueDecl>(declaration));
  }
}

bool DeclarationAnnotator::HandleTopLevelDecl(DeclGroupRef group)
{
  for (Decl *declaration : group)
  {
    visitDeclaration(declaration);
  }
  return true;
}

void DeclarationAnnotator::HandleInlineFunctionDefinition(FunctionDecl *function)
{
  if (isa<CXXMethodDecl>(function))
  {
    processDeclaration(function);
  }
}

void DeclarationAnnotator::HandleTranslationUnit(ASTContext &context)
{
  if (!d_requestFile)
  {
    return;
  }
  CallArgumentCollector collector(context);
  collector.TraverseDecl(context.getTranslationUnitDecl());
  for (Request &current : d_requests)
  {
    if (current.d_function)
    {
      collector.describeCalls(current.d_function, current.d_description);
    }
    *d_requestFile << json::Value(std::move(current.d_description)) << "\n";
  }
}

} // namespace airec
