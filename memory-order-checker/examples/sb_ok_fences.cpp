// Store buffering, correct: relaxed accesses separated by seq_cst fences.
// EXPECT: SAFE
#include <atomic>
#include <cassert>
#include <thread>

std::atomic<int> x{0}, y{0};
int r1 = 0, r2 = 0;

int main()
{
    std::thread a([] {
        x.store(1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        r1 = y.load(std::memory_order_relaxed);
    });
    std::thread b([] {
        y.store(1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        r2 = x.load(std::memory_order_relaxed);
    });
    a.join();
    b.join();
    assert(r1 == 1 || r2 == 1);
}
