// Lost update: every access is seq_cst, but load-then-store is not atomic.
// EXPECT: OTHER_BUG
#include <atomic>
#include <cassert>
#include <thread>

std::atomic<int> counter{0};

void increment()
{
    int v = counter.load(std::memory_order_seq_cst);
    counter.store(v + 1, std::memory_order_seq_cst);
}

int main()
{
    std::thread a(increment), b(increment);
    a.join();
    b.join();
    assert(counter.load() == 2);
}
