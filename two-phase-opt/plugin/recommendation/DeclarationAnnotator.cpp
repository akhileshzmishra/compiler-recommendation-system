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

DeclarationAnnotator::DeclarationAnnotator(CompilerInstance &Compiler)
    : d_compiler(Compiler), d_mangler(ItaniumMangleContext::create(Compiler.getASTContext(), Compiler.getDiagnostics()))
{
  if (auto RequestPath = PluginUtil::getEnvironment("AIREC_REQUESTS"))
  {
    std::error_code Error;
    d_requestFile = std::make_unique<llvm::raw_fd_ostream>(*RequestPath, Error);
  }
  if (auto RecommendationPath = PluginUtil::getEnvironment("AIREC_RECS"))
  {
    loadRecommendations(*RecommendationPath);
  }
}

void DeclarationAnnotator::report(const llvm::Twine &Message) { PluginUtil::report("recommend", Message); }

void DeclarationAnnotator::loadRecommendations(const std::string &Path)
{
  auto File = llvm::MemoryBuffer::getFile(Path);
  if (!File)
  {
    report("no recommendation file " + Path);
    return;
  }
  auto Parsed = json::parse((*File)->getBuffer());
  if (!Parsed)
  {
    report("recommendation file is not valid JSON, ignored: " + toString(Parsed.takeError()));
    return;
  }
  const json::Array *Entries = Parsed->getAsArray();
  if (!Entries)
  {
    return;
  }
  for (const json::Value &Entry : *Entries)
  {
    if (const json::Object *Recommendation = Entry.getAsObject())
    {
      if (auto Symbol = Recommendation->getString("symbol"))
      {
        d_recommendations[*Symbol].push_back(*Recommendation);
      }
    }
  }
}

bool DeclarationAnnotator::isSupported(const ValueDecl *Declaration) const
{
  const SourceManager &Sources = d_compiler.getSourceManager();
  if (Declaration->isInvalidDecl() || !Sources.isInMainFile(Sources.getExpansionLoc(Declaration->getLocation())))
  {
    return false;
  }
  if (auto *Function = dyn_cast<FunctionDecl>(Declaration))
  {
    return Function->doesThisDeclarationHaveABody() && !Function->isDependentContext() &&
           !isa<CXXConstructorDecl, CXXDestructorDecl>(Function);
  }
  auto *Variable = dyn_cast<VarDecl>(Declaration);
  return Variable && Variable->hasGlobalStorage() && Variable->hasInit() && !Variable->getType()->isDependentType();
}

std::string DeclarationAnnotator::mangledName(const ValueDecl *Declaration) const
{
  if (!d_mangler->shouldMangleDeclName(Declaration))
  {
    return Declaration->getName().str();
  }
  auto *Function = dyn_cast<FunctionDecl>(Declaration);
  std::string Name;
  llvm::raw_string_ostream Stream(Name);
  d_mangler->mangleName(Function ? GlobalDecl(Function) : GlobalDecl(cast<VarDecl>(Declaration)), Stream);
  return Name;
}

void DeclarationAnnotator::addRequest(const ValueDecl *Declaration, StringRef Symbol, StringRef SourceHash,
                                      StringRef Source)
{
  auto *Function = dyn_cast<FunctionDecl>(Declaration);
  json::Object Description{{"symbol", Symbol.str()},
                           {"name", Declaration->getQualifiedNameAsString()},
                           {"is", Function ? "function" : "variable"},
                           {"type", Declaration->getType().getAsString()},
                           {"source_hash", SourceHash.str()},
                           {"source", json::fixUTF8(Source)}};
  if (!Function)
  {
    Description["const"] = Declaration->getType().isConstQualified();
    Description["private_to_file"] = !Declaration->isExternallyVisible();
  }
  d_requests.push_back({Function ? Function->getCanonicalDecl() : nullptr, std::move(Description)});
}

void DeclarationAnnotator::attachRecommendation(ValueDecl *Declaration, const json::Object &Recommendation)
{
  json::Object Attached(Recommendation);
  // `this` and split arguments shift positions in the IR, so the apply phase finds the parameter by name.
  auto *Function = dyn_cast<FunctionDecl>(Declaration);
  if (auto Index = Recommendation.getInteger("param");
      Function && Index && *Index >= 0 && uint64_t(*Index) < Function->getNumParams())
  {
    Attached["param_name"] = Function->getParamDecl(*Index)->getName();
  }
  std::string Annotation = PluginUtil::AnnotationPrefix.str();
  llvm::raw_string_ostream(Annotation) << json::Value(std::move(Attached));
  Declaration->addAttr(AnnotateAttr::CreateImplicit(d_compiler.getASTContext(), Annotation, nullptr, 0));
}

void DeclarationAnnotator::processDeclaration(ValueDecl *Declaration)
{
  const size_t HashLength = 12;
  if (!isSupported(Declaration))
  {
    return;
  }
  const std::string Symbol = mangledName(Declaration);
  const StringRef Source = Lexer::getSourceText(CharSourceRange::getTokenRange(Declaration->getSourceRange()),
                                                d_compiler.getSourceManager(), d_compiler.getLangOpts());
  const std::string SourceHash =
      llvm::toHex(llvm::MD5::hash(llvm::arrayRefFromStringRef(Source)), true).substr(0, HashLength);
  if (d_requestFile)
  {
    addRequest(Declaration, Symbol, SourceHash, Source);
  }
  auto Found = d_recommendations.find(Symbol);
  if (Found == d_recommendations.end())
  {
    return;
  }
  for (const json::Object &Recommendation : Found->second)
  {
    auto ExpectedHash = Recommendation.getString("source_hash");
    if (ExpectedHash && *ExpectedHash == SourceHash)
    {
      attachRecommendation(Declaration, Recommendation);
    }
    else
    {
      report(Symbol + ": ignored, the source changed since the recommendation was made");
    }
  }
}

void DeclarationAnnotator::visitDeclaration(Decl *Declaration)
{
  if (auto *Namespace = dyn_cast<NamespaceDecl>(Declaration))
  {
    for (Decl *Member : Namespace->decls())
    {
      visitDeclaration(Member);
    }
  }
  else if (isa<FunctionDecl, VarDecl>(Declaration))
  {
    processDeclaration(cast<ValueDecl>(Declaration));
  }
}

bool DeclarationAnnotator::HandleTopLevelDecl(DeclGroupRef Group)
{
  for (Decl *Declaration : Group)
  {
    visitDeclaration(Declaration);
  }
  return true;
}

void DeclarationAnnotator::HandleInlineFunctionDefinition(FunctionDecl *Function)
{
  if (isa<CXXMethodDecl>(Function))
  {
    processDeclaration(Function);
  }
}

void DeclarationAnnotator::HandleTranslationUnit(ASTContext &Context)
{
  if (!d_requestFile)
  {
    return;
  }
  CallArgumentCollector Collector(Context);
  Collector.TraverseDecl(Context.getTranslationUnitDecl());
  for (Request &Current : d_requests)
  {
    if (Current.d_function)
    {
      Collector.describeCalls(Current.d_function, Current.d_description);
    }
    *d_requestFile << json::Value(std::move(Current.d_description)) << "\n";
  }
}

} // namespace airec
