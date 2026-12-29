#include <memory-order-checker/src/sites.h>

#include <memory-order-checker/src/find_orders.h>
#include <memory-order-checker/src/model_checker.h>

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Frontend/TextDiagnosticPrinter.h>
#include <clang/Tooling/CompilationDatabase.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <mutex>
#include <ranges>
#include <regex>
#include <set>

namespace mocheck {
namespace {

constexpr std::string_view orderPrefix = "memory_order_";
constexpr std::array<std::string_view, 6> orderNames{"relaxed", "consume", "acquire", "release", "acq_rel", "seq_cst"};

/// What an order guarantees, as a set of bits.
unsigned guarantees(Order order)
{
  constexpr unsigned acquire = 1, release = 2, totalOrder = 4;
  switch (order)
  {
  case Order::relaxed: return 0;
  case Order::consume:
  case Order::acquire: return acquire;
  case Order::release: return release;
  case Order::acq_rel: return acquire | release;
  case Order::seq_cst: return acquire | release | totalOrder;
  }
  std::unreachable();
}

std::vector<Order> accepted_orders(OpKind kind)
{
  using enum Order;
  switch (kind)
  {
  case OpKind::load: return {relaxed, acquire, seq_cst};
  case OpKind::store: return {relaxed, release, seq_cst};
  case OpKind::read_modify_write: return {relaxed, acquire, release, acq_rel, seq_cst};
  case OpKind::unknown: return {seq_cst};
  }
  std::unreachable();
}

bool is_word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

bool is_space(char c) { return std::isspace(static_cast<unsigned char>(c)); }

struct Call {
  std::string d_name;
  int d_argument = 0;
};

/// The call whose argument list holds `pos`. This reads the text rather than the
/// AST so that macros and uninstantiated templates are handled the same way.
Call enclosing_call(std::string_view src, std::size_t pos)
{
  int depth = 0, argument = 0;
  for (std::size_t i = pos; i-- > 0;)
  {
    const char c = src[i];
    if (c == ')' || c == ']' || c == '}')
    {
      ++depth;
    }
    else if (c == '(' || c == '[' || c == '{')
    {
      if (depth-- > 0)
      {
        continue;
      }
      if (c != '(')
      {
        return {"", argument};
      }
      std::size_t end = i;
      while (end > 0 && is_space(src[end - 1]))
      {
        --end;
      }
      std::size_t begin = end;
      while (begin > 0 && is_word(src[begin - 1]))
      {
        --begin;
      }
      return {std::string(src.substr(begin, end - begin)), argument};
    }
    else if (c == ',' && depth == 0)
    {
      ++argument;
    }
    else if (c == ';' && depth == 0)
    {
      break;
    }
  }
  return {};
}

OpKind op_kind(const Call &call)
{
  std::string_view base = call.d_name;
  int argument = call.d_argument;
  if (base == "atomic_thread_fence")
  {
    return OpKind::read_modify_write;
  }
  if (base.ends_with("_explicit"))
  {
    base.remove_suffix(std::string_view("_explicit").size());
  }
  if (base.starts_with("atomic_"))
  {
    base.remove_prefix(std::string_view("atomic_").size());
    --argument; // the C functions take the object as an extra argument
  }
  if (base.starts_with("compare_exchange"))
  {
    return argument >= 3 ? OpKind::load : OpKind::read_modify_write;
  }
  if (base == "load" || base == "test")
  {
    return OpKind::load;
  }
  if (base == "store" || base == "clear" || base == "flag_clear")
  {
    return OpKind::store;
  }
  if (base == "exchange" || base == "test_and_set" || base == "flag_test_and_set" || base.starts_with("fetch_"))
  {
    return OpKind::read_modify_write;
  }
  return OpKind::unknown;
}

/// The line holding `offset`, trimmed and without a trailing comment.
std::string line_text(const std::string &src, std::size_t offset)
{
  const std::size_t newline = src.rfind('\n', offset);
  const std::size_t begin = newline == std::string::npos ? 0 : newline + 1;
  std::string line = src.substr(begin, src.find('\n', offset) - begin);
  static const std::regex comment(R"(\s*(//.*|/\*.*\*/\s*)$)");
  line = std::regex_replace(line, comment, "");
  line.erase(line.begin(), std::ranges::find_if_not(line, is_space));
  while (!line.empty() && is_space(line.back()))
  {
    line.pop_back();
  }
  return line;
}

} // namespace

OrderVisitor::OrderVisitor(const clang::SourceManager &sources, std::set<std::size_t> &offsets)
    : d_sources(sources), d_offsets(offsets)
{
}

bool OrderVisitor::VisitDeclRefExpr(clang::DeclRefExpr *ref)
{
  const clang::IdentifierInfo *id = ref->getDecl()->getIdentifier();
  const auto loc = d_sources.getSpellingLoc(ref->getLocation());
  if (id && id->getName().starts_with(orderPrefix) && d_sources.isWrittenInMainFile(loc))
  {
    d_offsets.insert(d_sources.getFileOffset(loc));
  }
  return true;
}

void OrderConsumer::HandleTranslationUnit(clang::ASTContext &context)
{
  const auto &sources = context.getSourceManager();
  d_text = sources.getBufferData(sources.getMainFileID()).str();
  OrderVisitor(sources, d_offsets).TraverseDecl(context.getTranslationUnitDecl());
}

FindOrders::FindOrders(std::set<std::size_t> &offsets, std::string &text, llvm::raw_ostream &messages)
    : d_offsets(offsets), d_text(text), d_messages(messages)
{
}

std::unique_ptr<clang::ASTConsumer> FindOrders::Action::CreateASTConsumer(clang::CompilerInstance &, llvm::StringRef)
{
  return std::make_unique<OrderConsumer>(d_out.d_offsets, d_out.d_text);
}

bool FindOrders::Action::PrepareToExecuteAction(clang::CompilerInstance &compiler)
{
  compiler.setVerboseOutputStream(d_out.d_messages);
  return true;
}

std::string_view name(Order order) { return orderNames[std::to_underlying(order)]; }

std::optional<Order> parse_order(std::string_view text)
{
  const auto it = std::ranges::find(orderNames, text);
  if (it == orderNames.end())
  {
    return std::nullopt;
  }
  return static_cast<Order>(it - orderNames.begin());
}

std::vector<Order> Site::stronger() const
{
  const unsigned have = guarantees(d_order);
  auto orders = accepted_orders(d_kind);
  std::erase_if(orders, [&](Order o) { return guarantees(o) == have || (guarantees(o) & have) != have; });
  return orders;
}

std::expected<Source, std::string> find_sites(const std::filesystem::path &path, const std::vector<std::string> &flags)
{
  if (!std::filesystem::is_regular_file(path))
  {
    return std::unexpected("no such file: " + path.string());
  }

  std::vector<std::string> args = flags;
  for (const auto &dir : include_dirs())
  {
    args.insert(args.end(), {"-I", dir});
  }
  args.insert(args.end(), {"-resource-dir", MOCHECK_CLANG_RESOURCE_DIR});

  std::set<std::size_t> offsets;
  std::string text, messages;
  {
    // ClangTool changes the working directory of the process while it runs.
    static std::mutex oneAtATime;
    const std::scoped_lock lock(oneAtATime);
    llvm::raw_string_ostream stream(messages);
    clang::TextDiagnosticPrinter printer(stream, new clang::DiagnosticOptions);
    const clang::tooling::FixedCompilationDatabase commands(".", args);
    clang::tooling::ClangTool tool(commands, {path.string()});
    tool.setDiagnosticConsumer(&printer);
    tool.setPrintErrorMessage(false);
    FindOrders finder(offsets, text, stream);
    if (tool.run(&finder) != 0)
    {
      return std::unexpected(messages.substr(0, messages.find_last_not_of("\n") + 1));
    }
  }

  Source source{std::move(text), {}};
  const std::string &src = source.d_text;
  for (const std::size_t offset : offsets)
  {
    const auto token = std::string_view(src).substr(offset);
    if (!token.starts_with(orderPrefix))
    {
      continue;
    }
    const auto rest = token.substr(orderPrefix.size());
    const auto length = std::ranges::find_if_not(rest, is_word) - rest.begin();
    const auto order = parse_order(rest.substr(0, length));
    if (!order)
    {
      continue;
    }
    const Call call = enclosing_call(src, offset);
    const auto line = 1 + std::ranges::count(std::string_view(src).substr(0, offset), '\n');
    source.d_sites.push_back(
        {offset, *order, call.d_name, static_cast<int>(line), line_text(src, offset), op_kind(call)});
  }
  return source;
}

std::string rewrite(const Source &source, const Change &change)
{
  std::string text = source.d_text;
  for (const auto &[index, order] : change | std::views::reverse)
  {
    const Site &site = source.d_sites[index];
    text.replace(site.d_offset + orderPrefix.size(), name(site.d_order).size(), name(order));
  }
  return text;
}

} // namespace mocheck
