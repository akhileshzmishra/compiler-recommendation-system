// Reads the constant contents of a map from its initialiser.
#pragma once
#include <clang/AST/ASTContext.h>
#include <clang/AST/Expr.h>
#include <const-map-fold/plugin/MapInfo.h>
#include <optional>
#include <utility>

namespace cmf {

class InitReader {
public:
  explicit InitReader(clang::ASTContext &c) : d_ctx(c) {}

  static const clang::Expr *strip(const clang::Expr *e);

  bool supported(clang::QualType t, bool key);

  static bool isCharPtr(clang::QualType t);

  std::optional<Component> fromAPValue(const clang::APValue &v, clang::QualType to);

  std::optional<clang::APValue> evaluate(const clang::Expr *e);

  std::optional<Component> read(const clang::Expr *e, clang::QualType to);

  std::optional<std::pair<Component, Component>> readPair(const clang::Expr *e, clang::QualType kt, clang::QualType vt);

  bool readMap(const clang::Expr *e, clang::QualType kt, clang::QualType vt, cmf::MapInfo &info);

private:
  clang::ASTContext &d_ctx;
};

} // namespace cmf
