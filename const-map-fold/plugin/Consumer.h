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
  Consumer(clang::CompilerInstance &ci, bool trust) : d_ci(ci), d_trust(trust) {}

  void HandleTranslationUnit(clang::ASTContext &ctx) override;

private:
  clang::CompilerInstance &d_ci;
  bool d_trust;

  void remark(clang::SourceLocation l, const std::string &msg);

  std::string examine(clang::ASTContext &ctx, Collector &col, clang::VarDecl *v, cmf::MapInfo &info,
                      clang::SourceLocation &loc);

  // std::less<Key> itself, not specialised, comparing with the built-in '<'.
  static bool comparatorOk(clang::QualType cmp, clang::QualType kt);

  static bool layout(clang::ASTContext &ctx, const clang::CXXRecordDecl *map, clang::QualType kt, clang::QualType vt,
                     cmf::MapInfo &info);
};

} // namespace cmf
