#include "fix_search.h"

#include "parallel.h"

#include <algorithm>
#include <iterator>
#include <ranges>

namespace mocheck {
namespace {

// Beyond this many pairs, trying them all costs more than the greedy search.
constexpr std::size_t max_pairs = 150;

} // namespace

FixSearch::Status FixSearch::status(const Change &change)
{
    {
        const std::scoped_lock lock(mutex_);
        if (const auto it = cache_.find(change); it != cache_.end())
            return it->second;
    }
    const Status result = check_(rewrite(source_, change)).status;
    const std::scoped_lock lock(mutex_);
    cache_.emplace(change, result);
    return result;
}

bool FixSearch::had_unknown() const
{
    const std::scoped_lock lock(mutex_);
    return std::ranges::contains(cache_ | std::views::values, Status::unknown);
}

/// Weaken each changed order as far as the program still passes.
Change FixSearch::lower(Change change)
{
    for (const auto &[index, strongest] : Change(change)) {
        Change trial = change;
        trial.erase(index);
        if (passes(trial)) {
            change = trial;
            continue;
        }
        for (const Order order : source_.sites[index].stronger()) {
            trial[index] = order;
            if (passes(trial)) {
                change = trial;
                break;
            }
        }
    }
    return change;
}

std::vector<Change> FixSearch::fixes_among(const std::vector<Change> &candidates)
{
    const std::size_t workers = std::thread::hardware_concurrency();
    std::vector<char> ok(candidates.size()); // not vector<bool>: written from many threads
    parallel_for(candidates.size(), workers, [&](std::size_t i) { ok[i] = passes(candidates[i]); });

    std::vector<Change> fixes;
    for (std::size_t i = 0; i < candidates.size(); ++i)
        if (ok[i])
            fixes.push_back(candidates[i]);
    parallel_for(fixes.size(), workers, [&](std::size_t i) { fixes[i] = lower(fixes[i]); });
    return fixes;
}

std::optional<std::vector<Change>> FixSearch::run()
{
    Change strongest;
    for (std::size_t i = 0; i < source_.sites.size(); ++i)
        if (const auto orders = source_.sites[i].stronger(); !orders.empty())
            strongest[i] = orders.back();
    if (strongest.empty())
        return std::vector<Change>{};
    if (const Status s = status(strongest); s == Status::unknown)
        return std::nullopt;
    else if (s == Status::fail)
        return std::vector<Change>{};

    std::vector<Change> singles, pairs;
    for (auto a = strongest.begin(); a != strongest.end(); ++a) {
        singles.push_back({*a});
        for (auto b = std::next(a); b != strongest.end(); ++b)
            pairs.push_back({*a, *b});
    }
    if (auto fixes = fixes_among(singles); !fixes.empty())
        return fixes;
    if (pairs.size() <= max_pairs)
        if (auto fixes = fixes_among(pairs); !fixes.empty())
            return fixes;
    return std::vector{lower(strongest)};
}

} // namespace mocheck
