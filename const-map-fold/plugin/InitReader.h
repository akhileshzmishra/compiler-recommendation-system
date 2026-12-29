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
  explicit InitReader(clang::ASTContext &C) : Ctx(C) {}

  static const clang::Expr *strip(const clang::Expr *E);

  bool supported(clang::QualType T, bool Key);

  static bool isCharPtr(clang::QualType T);

  std::optional<Component> fromAPValue(const clang::APValue &V, clang::QualType To);

  std::optional<clang::APValue> evaluate(const clang::Expr *E);

  std::optional<Component> read(const clang::Expr *E, clang::QualType To);

  std::optional<std::pair<Component, Component>> readPair(const clang::Expr *E, clang::QualType KT, clang::QualType VT);

  bool readMap(const clang::Expr *E, clang::QualType KT, clang::QualType VT, cmf::MapInfo &Info);

private:
  clang::ASTContext &Ctx;
};

} // namespace cmf
