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
  Consumer(clang::CompilerInstance &CI, bool Trust) : CI(CI), Trust(Trust) {}

  void HandleTranslationUnit(clang::ASTContext &Ctx) override;

private:
  clang::CompilerInstance &CI;
  bool Trust;

  void remark(clang::SourceLocation L, const std::string &Msg);

  std::string examine(clang::ASTContext &Ctx, Collector &Col, clang::VarDecl *V, cmf::MapInfo &Info,
                      clang::SourceLocation &Loc);

  // std::less<Key> itself, not specialised, comparing with the built-in '<'.
  static bool comparatorOk(clang::QualType Cmp, clang::QualType KT);

  static bool layout(clang::ASTContext &Ctx, const clang::CXXRecordDecl *Map, clang::QualType KT, clang::QualType VT,
                     cmf::MapInfo &Info);
};

} // namespace cmf
