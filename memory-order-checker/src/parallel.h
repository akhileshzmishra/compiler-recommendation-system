#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <thread>
#include <vector>

namespace mocheck {

/// Call `body(i)` for every i below `count`, on up to `workers` threads.
template <class Body> void parallel_for(std::size_t count, std::size_t workers, Body body)
{
    std::atomic<std::size_t> next{0};
    std::vector<std::jthread> pool;
    for (std::size_t w = 0; w < std::min(count, std::max<std::size_t>(workers, 1)); ++w)
        pool.emplace_back([&] {
            // Only the counter is shared; joining the threads publishes the results.
            for (std::size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < count;)
                body(i);
        });
}

} // namespace mocheck
