// Counts the calls to each function in this file, and the constant integer
// arguments they pass.
#pragma once
#include <clang/AST/RecursiveASTVisitor.h>
#include <cstdint>
#include <llvm/Support/JSON.h>
#include <map>

namespace airec {

class CallArgumentCollector : public clang::RecursiveASTVisitor<CallArgumentCollector> {
public:
  explicit CallArgumentCollector(clang::ASTContext &context) : d_context(context) {}

  // Called by Clang for every call; the name is fixed.
  bool VisitCallExpr(clang::CallExpr *call);

  // Adds "calls_in_file" and "constant_arguments", as {"param": {"value": count}},
  // if the function is called in this file.
  void describeCalls(const clang::FunctionDecl *function, llvm::json::Object &description) const;

private:
  using ValueCounts = std::map<int64_t, int64_t>;

  struct FunctionCalls {
    int64_t d_callCount = 0;
    std::map<unsigned, ValueCounts> d_constantArguments{}; // by parameter index
  };

  clang::ASTContext &d_context;
  std::map<const clang::FunctionDecl *, FunctionCalls> d_callsByFunction{};
};

} // namespace airec
