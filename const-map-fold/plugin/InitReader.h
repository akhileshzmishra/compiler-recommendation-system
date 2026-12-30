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
  explicit InitReader(clang::ASTContext &context) : d_context(context) {}

  static const clang::Expr *strip(const clang::Expr *expression);

  bool supported(clang::QualType type, bool isKey);

  static bool isCharPtr(clang::QualType type);

  std::optional<Component> fromAPValue(const clang::APValue &value, clang::QualType targetType);

  std::optional<clang::APValue> evaluate(const clang::Expr *expression);

  std::optional<Component> read(const clang::Expr *expression, clang::QualType targetType);

  std::optional<std::pair<Component, Component>> readPair(const clang::Expr *expression, clang::QualType keyType,
                                                          clang::QualType valueType);

  bool readMap(const clang::Expr *expression, clang::QualType keyType, clang::QualType valueType, cmf::MapInfo &info);

private:
  clang::ASTContext &d_context;
};

} // namespace cmf
