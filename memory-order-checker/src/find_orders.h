#pragma once
#include <clang/AST/ASTConsumer.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/raw_ostream.h>

#include <cstddef>
#include <memory>
#include <set>
#include <string>

namespace mocheck {

/// Collects the offsets of memory_order_* names written in the main file.
class OrderVisitor : public clang::RecursiveASTVisitor<OrderVisitor> {
public:
  OrderVisitor(const clang::SourceManager &sources, std::set<std::size_t> &offsets);

  bool shouldVisitTemplateInstantiations() const { return true; }

  bool VisitDeclRefExpr(clang::DeclRefExpr *ref);

private:
  const clang::SourceManager &d_sources;
  std::set<std::size_t> &d_offsets;
};

class OrderConsumer : public clang::ASTConsumer {
public:
  OrderConsumer(std::set<std::size_t> &offsets, std::string &text) : d_offsets(offsets), d_text(text) {}

  void HandleTranslationUnit(clang::ASTContext &context) override;

private:
  std::set<std::size_t> &d_offsets;
  std::string &d_text;
};

/// Runs OrderConsumer and sends everything Clang prints to `messages`.
class FindOrders : public clang::tooling::FrontendActionFactory {
public:
  FindOrders(std::set<std::size_t> &offsets, std::string &text, llvm::raw_ostream &messages);

  std::unique_ptr<clang::FrontendAction> create() override { return std::make_unique<Action>(*this); }

private:
  struct Action : clang::ASTFrontendAction {
    FindOrders &d_out;

    explicit Action(FindOrders &o) : d_out(o) {}

    std::unique_ptr<clang::ASTConsumer> CreateASTConsumer(clang::CompilerInstance &, llvm::StringRef) override;

    bool PrepareToExecuteAction(clang::CompilerInstance &compiler) override;
  };

  std::set<std::size_t> &d_offsets;
  std::string &d_text;
  llvm::raw_ostream &d_messages;
};

} // namespace mocheck
