// Small questions about declarations and types of the standard library.
#pragma once
#include <clang/AST/DeclCXX.h>
#include <clang/AST/Type.h>
#include <llvm/ADT/StringRef.h>

namespace cmf {

class AstUtil {
public:
  AstUtil() = delete;

  // The plain name, or an empty string for operators and other nameless declarations.
  static llvm::StringRef nameOf(const clang::NamedDecl *declaration);

  // True for a class of this name in namespace std. References are looked through.
  static bool isStdRecord(const clang::CXXRecordDecl *record, llvm::StringRef name);
  static bool isStdRecord(clang::QualType type, llvm::StringRef name);

  static bool isStdString(clang::QualType type, const clang::ASTContext &context);

  // Decl::isInStdNamespace looks only at the direct parent, so this asks the class.
  static bool isStdFunction(const clang::FunctionDecl *function);
};

} // namespace cmf
