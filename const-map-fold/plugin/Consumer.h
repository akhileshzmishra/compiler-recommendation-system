// Examines every map in a file and records those that can be folded.
#pragma once
#include <clang/AST/ASTConsumer.h>
#include <clang/Frontend/CompilerInstance.h>
#include <const-map-fold/plugin/Collector.h>
#include <const-map-fold/plugin/MapInfo.h>
#include <string>

namespace cmf {

class Consumer : public clang::ASTConsumer {
public:
  Consumer(clang::CompilerInstance &compiler, const bool trust) : d_compiler(compiler), d_trust(trust) {}

  void HandleTranslationUnit(clang::ASTContext &context) override;

private:
  clang::CompilerInstance &d_compiler;
  const bool d_trust;

  void remark(clang::SourceLocation location, const std::string &message) const;

  std::string examine(clang::ASTContext &context, Collector &collector, clang::VarDecl *variable, cmf::MapInfo &info,
                      clang::SourceLocation &location) const;

  // std::less<Key> itself, not specialised, comparing with the built-in '<'.
  static bool comparatorOk(clang::QualType comparator, clang::QualType keyType);

  static bool layout(clang::ASTContext &context, const clang::CXXRecordDecl *mapClass, clang::QualType keyType,
                     clang::QualType valueType, cmf::MapInfo &info);
};

} // namespace cmf
