#pragma once

#include <cstddef>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mocheck {

enum class Order { relaxed, consume, acquire, release, acq_rel, seq_cst };

std::string_view name(Order order);
std::optional<Order> parse_order(std::string_view text);

enum class OpKind { load, store, read_modify_write, unknown };

/// One memory_order_* token in the source file.
struct Site {
    std::size_t offset;
    Order order;
    std::string op; // name of the enclosing call, empty if there is none
    int line;
    std::string text; // the source line, without a trailing comment
    OpKind kind;

    /// Orders this operation accepts that guarantee more, weakest first.
    std::vector<Order> stronger() const;
};

struct Source {
    std::string text;
    std::vector<Site> sites; // by increasing offset
};

/// New orders, keyed by index into Source::sites.
using Change = std::map<std::size_t, Order>;

/// Use Clang to find every memory_order_* reference written in the main file.
/// The error is Clang's own message.
std::expected<Source, std::string> find_sites(const std::filesystem::path &path,
                                              const std::vector<std::string> &flags);

std::string rewrite(const Source &source, const Change &change);

} // namespace mocheck
